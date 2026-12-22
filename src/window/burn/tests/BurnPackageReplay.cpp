#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "../../../../effects/burn/ground_record.hpp"
#include "GlHarness.hpp"
#include "compute/tests/DrmEglContext.hpp"
#include "shader/GlesRuntime.hpp"
#include "window/burn/BurnMaterial.hpp"
#include "window/burn/BurnShaders.hpp"

namespace s = hyprimate::shader;
using hyprimate::Box;
namespace {
    constexpr unsigned WIDTH = 96, HEIGHT = 64, CANVAS_W = 384, CANVAS_H = 256;
    constexpr Box CAPTURE{200, 180, WIDTH, HEIGHT};
    std::uint64_t replay_seed = 0x879a43d6f219b012ULL;
    constexpr double DT = 1.0 / 64.0, DURATION = 1.5;
    void require(bool ok, const std::string &message) {
        if (!ok) throw std::runtime_error(message);
    }
    void put(double (&v)[4], Box b) {
        v[0] = b.x;
        v[1] = b.y;
        v[2] = b.w;
        v[3] = b.h;
    }
    HyprimateWindowObservationV1 observation(std::uint64_t tick) {
        HyprimateWindowObservationV1 o{};
        o.tick = tick;
        o.acquisition_seed = replay_seed + 1;
        o.event_seed = replay_seed;
        o.event = HYPRIMATE_OPEN;
        o.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        o.phase = HYPRIMATE_WINDOW_OBSERVE;
        o.flags = HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
        if (tick == 1) o.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
        o.delta_s = DT;
        o.event_elapsed_s = tick * DT;
        o.requested_duration_s = DURATION;
        o.scale = 1;
        put(o.body, CAPTURE);
        put(o.capture, CAPTURE);
        put(o.goal_body, CAPTURE);
        put(o.rest_capture, CAPTURE);
        put(o.screen, {0, 0, 1280, 960});
        put(o.work_area, {0, 0, 1280, 960});
        return o;
    }
    GLuint texture(unsigned w, unsigned h, const void *data = nullptr) {
        GLuint result = 0;
        glGenTextures(1, &result);
        glBindTexture(GL_TEXTURE_2D, result);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        return result;
    }
    GLuint framebuffer(GLuint color) {
        GLuint f = 0;
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "framebuffer incomplete");
        return f;
    }
    std::vector<unsigned char> pixels(GLuint f, unsigned w = CANVAS_W, unsigned h = CANVAS_H) {
        std::vector<unsigned char> data(std::size_t(w) * h * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
        return data;
    }
    void compare(
        const std::vector<unsigned char> &a, const std::vector<unsigned char> &b, unsigned tick) {
        std::size_t bad = 0, covered = 0;
        for (std::size_t p = 0; p < a.size(); p += 4) {
            covered += a[p + 3] != 0 || b[p + 3] != 0;
            bool differs = false;
            for (unsigned c = 0; c < 4; ++c) differs |= std::abs(int(a[p + c]) - int(b[p + c])) > 3;
            bad += differs;
        }
        require(bad <= std::max<std::size_t>(4, covered / 500),
            "RGBA mismatch at tick " + std::to_string(tick) + ": " + std::to_string(bad));
    }
    template <typename ConfigureRounding>
    bool check_rounded_replay(s::Instance &instance,
        const s::Source &source,
        const s::Target &target,
        unsigned tick,
        std::string &error,
        const std::vector<unsigned char> &baseline,
        unsigned canvas_width,
        unsigned canvas_height,
        unsigned window_x,
        unsigned window_y,
        unsigned window_width,
        unsigned window_height,
        ConfigureRounding configure) {
        const auto render = [&](float radius, float power) {
            auto candidate = target;
            configure(candidate, radius, power);
            require(
                instance.render_window(source, candidate, s::WindowDrawMode::Replay, tick, error),
                "rounded replay: " + error);
            return pixels(candidate.framebuffer, canvas_width, canvas_height);
        };
        const auto square = render(0, 2);
        const auto circle = render(12, 2);
        const auto superellipse = render(12, 4);
        compare(baseline, square, tick);
        const auto alpha = [&](const std::vector<unsigned char> &frame, unsigned x, unsigned y) {
            return frame[(std::size_t(window_y + y) * canvas_width + window_x + x) * 4 + 3];
        };
        const std::array<std::array<unsigned, 2>, 4> corners{{{2, 2},
            {window_width - 3, 2},
            {2, window_height - 3},
            {window_width - 3, window_height - 3}}};
        unsigned checked_corners = 0;
        for (const auto &corner : corners) {
            const auto [x, y] = corner;
            if (alpha(square, x, y) <= 16) continue;
            require(alpha(circle, x, y) + 4 < alpha(square, x, y),
                "circular rounding did not remove retained material at a visible corner");
            require(alpha(superellipse, x, y) > alpha(circle, x, y) + 8,
                "rounding exponent did not change superelliptical corner coverage");
            ++checked_corners;
        }
        if (checked_corners == 0)
            return false;  // Caller retries at later ticks; seeded fronts expose corners at
                           // different ticks.
        const auto edge = (std::size_t(window_y + 3) * canvas_width + window_x + 3) * 4;
        const int squareAlpha = square[edge + 3], roundedAlpha = circle[edge + 3];
        require(squareAlpha > 16 && roundedAlpha * 4 > squareAlpha &&
                    roundedAlpha * 4 < squareAlpha * 3,
            "rounded-edge probe is not partially covering translucent source");
        for (unsigned c = 0; c < 3; ++c)
            require(std::abs(int(circle[edge + c]) * squareAlpha -
                             int(square[edge + c]) * roundedAlpha) <= 2 * squareAlpha,
                "premultiplied edge RGB did not scale with rounded alpha");
        const unsigned centerX = window_width / 2, centerY = window_height / 2;
        const auto center =
            (std::size_t(window_y + centerY) * canvas_width + window_x + centerX) * 4;
        for (unsigned c = 0; c < 4; ++c)
            require(std::abs(int(square[center + c]) - int(circle[center + c])) <= 3 &&
                        std::abs(int(square[center + c]) - int(superellipse[center + c])) <= 3,
                "rounding changed central source content");
        return true;
    }

    bool check_open_rim_rounding(s::Instance &instance,
        const s::Source &source,
        const s::Target &target,
        unsigned tick,
        std::string &error,
        const std::vector<unsigned char> &unrounded,
        const std::vector<unsigned char> &source_only) {
        auto square_target = target;
        square_target.window_rounding = 0;
        square_target.window_rounding_power = 2;
        require(
            instance.render_window(source, square_target, s::WindowDrawMode::Replay, tick, error),
            "square Open rim replay: " + error);
        const auto square = pixels(square_target.framebuffer, CANVAS_W, CANVAS_H);
        compare(unrounded, square, tick);
        auto rounded_target = target;
        rounded_target.window_rounding = 12;
        rounded_target.window_rounding_power = 2;
        require(
            instance.render_window(source, rounded_target, s::WindowDrawMode::Replay, tick, error),
            "rounded Open rim replay: " + error);
        const auto rounded = pixels(rounded_target.framebuffer, CANVAS_W, CANVAS_H);
        const std::array<std::array<unsigned, 2>, 4> corners{
            {{0, 0}, {WIDTH - 13, 0}, {0, HEIGHT - 13}, {WIDTH - 13, HEIGHT - 13}}};
        for (const auto &[cornerX, cornerY] : corners) {
            for (unsigned dy = 0; dy < 13; ++dy)
                for (unsigned dx = 0; dx < 13; ++dx) {
                    const unsigned x = cornerX + dx, y = cornerY + dy;
                    constexpr float radius = 12.0F, smoothing = 0.58788F;
                    const unsigned edgeX = cornerX == 0 ? dx : 12 - dx;
                    const unsigned edgeY = cornerY == 0 ? dy : 12 - dy;
                    const float px = 12.0F - (static_cast<float>(edgeX) + 0.5F) +
                                     1.0F / static_cast<float>(WIDTH);
                    const float py = 12.0F - (static_cast<float>(edgeY) + 0.5F) +
                                     1.0F / static_cast<float>(HEIGHT);
                    if (px + py <= radius || std::hypot(px, py) <= radius + smoothing + 0.5F)
                        continue;
                    const auto p = (std::size_t(96 + y) * CANVAS_W + 144 + x) * 4;
                    if (source_only[p + 3] != 0 || square[p + 3] <= 3 ||
                        square[p] <= square[p + 1] + 2 || square[p + 1] <= square[p + 2] + 1)
                        continue;
                    require(rounded[p] <= 3 && rounded[p + 1] <= 3 && rounded[p + 2] <= 3 &&
                                rounded[p + 3] <= 3,
                        "rounded Open sheet leaked rim RGB or alpha beyond the window corner");
                    return true;
                }
        }
        return false;
    }
    double thread_cpu_ms() {
        timespec t{};
        require(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0, "thread CPU clock failed");
        return double(t.tv_sec) * 1000 + double(t.tv_nsec) / 1e6;
    }
    struct TailSample {
        double update_wall, update_cpu, finish_wall, finish_cpu, render_wall, render_cpu;
        std::uint64_t upload;
    };
    void tail_cost(
        s::Program &program, std::string &error, bool buffers, bool finish_after_update) {
        constexpr unsigned wValue = 1280, hValue = 960, warm = 96, phase = 96, limit = 2048,
                           scratchValue = 64;
        constexpr Box capture{200, 180, 440, 300};
        const GLuint color = texture(wValue, hValue), fbo = framebuffer(color);
        const GLuint scratchColor = texture(scratchValue, scratchValue),
                     scratchFbo = framebuffer(scratchColor);
        const s::Target scratch{scratchFbo, scratchColor, scratchValue, scratchValue};
        s::Target target{fbo, color, wValue, hValue};
        target.clear_before_render = true;
        s::Instance visual;
        require(visual.initialize_continuation(program, 1, wValue, hValue, error), error);
        HyprimateContinuationScreenV1 screen{1, 0, DT, wValue, hValue, {0, 0}};
        const HyprimateContinuationOutputV1 output{{0, 0, wValue, hValue}, 1, 11, 0, 1};
        BurnGroundRecord record{};
        record.event = HYPRIMATE_CLOSE;
        record.flags = HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | HYPRIMATE_WINDOW_DYING;
        record.seed_lo = static_cast<std::uint32_t>(replay_seed);
        record.seed_hi = static_cast<std::uint32_t>(replay_seed >> 32);
        record.capture[0] = capture.x;
        record.capture[1] = capture.y;
        record.capture[2] = capture.w;
        record.capture[3] = capture.h;
        record.elapsed_s = DT;
        record.variation = .7F;
        record.front_width = .055F;
        record.fragment_density = .55F;
        record.smoke_density = .22F;
        record.ember_density = .65F;
        record.wind_strength = 100;
        record.gravity_strength = 300;
        record.scorch_lifetime = 1.4F;
        record.healing_duration = 1.8F;
        hyprimate::BurnParams const params;
        hyprimate::BurnSimulation simulation;
        simulation.close(capture, params, replay_seed);
        std::vector<TailSample> samples;
        samples.reserve(phase);
        unsigned terminal = 0, phase_updates = 0;
        std::uint64_t frame_checksum = 0;
        for (unsigned tick = 1; tick <= limit; ++tick) {
            screen.tick = tick;
            screen.elapsed_s = tick * DT;
            s::ContinuationInput input{71, 0, 11, std::as_bytes(std::span(&record, 1))};
            std::span<const s::ContinuationInput> inputs;
            if (tick <= warm) {
                simulation.advance(DT, capture);
                record.progress = static_cast<float>(simulation.front().progress);
                input.progress = record.progress;
                inputs = std::span(&input, 1);
            }
            HyprimateContinuationFrameResultV1 result{};
            std::array<HyprimateContinuationDrawV1, 1> draws{};
            const bool measured = tick > warm && tick <= warm + phase;
            if (measured) ++phase_updates;
            const auto beforeUpload = visual.statistics().upload_bytes;
            const auto wallStart = std::chrono::steady_clock::now();
            const double cpuStart = thread_cpu_ms();
            const bool updated = buffers && tick > 1
                                     ? visual.update_continuation_buffers(
                                           screen, output, inputs, result, draws, error)
                                     : visual.update_continuation(
                                           screen, output, inputs, scratch, result, draws, error);
            const double cpuUpdate = thread_cpu_ms();
            const auto wallUpdate = std::chrono::steady_clock::now();
            require(updated, "tail update: " + error);
            require(result.draw_count <= 1, "unexpected visual draw count");
            double finish_cpu = 0, finish_wall = 0;
            if (finish_after_update) {
                const auto finishStart = std::chrono::steady_clock::now();
                const double finishCpuStart = thread_cpu_ms();
                glFinish();
                finish_cpu = thread_cpu_ms() - finishCpuStart;
                finish_wall = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - finishStart)
                                  .count();
            }
            double render_cpu = 0, render_wall = 0;
            if (result.draw_count) {
                const auto renderStart = std::chrono::steady_clock::now();
                const double renderCpuStart = thread_cpu_ms();
                const bool rendered = visual.render_continuation(0, target, error);
                render_cpu = thread_cpu_ms() - renderCpuStart;
                render_wall = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - renderStart)
                                  .count();
                require(rendered, "tail render: " + error);
            }
            require(visual.accept_continuation(tick), "tail candidate acceptance");
            if (measured && result.draw_count) {
                samples.push_back(
                    {std::chrono::duration<double, std::milli>(wallUpdate - wallStart).count(),
                        cpuUpdate - cpuStart,
                        finish_wall,
                        finish_cpu,
                        render_wall,
                        render_cpu,
                        visual.statistics().upload_bytes - beforeUpload});
            }
            if (tick == warm + phase && result.draw_count) {
                // Read only after the last measured submission, never inside the timing scopes.
                const auto rgba = pixels(fbo, wValue, hValue);
                require(glGetError() == GL_NO_ERROR, "tail checkpoint readback failed");
                frame_checksum = 14695981039346656037ULL;
                for (const auto byte : rgba)
                    frame_checksum = (frame_checksum ^ byte) * 1099511628211ULL;
            }
            if (result.status == HYPRIMATE_CONTINUATION_COMPLETE) {
                terminal = tick;
                break;
            }
            require(result.status == HYPRIMATE_CONTINUATION_RUNNING, "unexpected tail status");
        }
        require(terminal > warm + phase && phase_updates == phase && samples.size() == phase,
            "tail did not draw the full measured phase and complete");
        const auto report = [&](const char *name, auto value) {
            std::vector<double> values;
            values.reserve(samples.size());
            for (const auto &sample : samples) values.push_back(value(sample));
            std::sort(values.begin(), values.end());
            const auto percentile = [&](double p) {
                return values[static_cast<std::size_t>(std::ceil(p * values.size())) - 1];
            };
            std::printf("%s p50=%.3f p95=%.3f p99=%.3f max=%.3f\n",
                name,
                percentile(.50),
                percentile(.95),
                percentile(.99),
                values.back());
        };
        std::printf(
            "Tail cost: seed=0x%llx dt=%.9f warm=%u phase=%.3fs "
            "phase_updates=%u accepted_drawn=%zu complete_tick=%u checkpoint_rgba64=%016llx "
            "update=%s finish_after_update=%s\n",
            static_cast<unsigned long long>(replay_seed),
            DT,
            warm,
            phase * DT,
            phase_updates,
            samples.size(),
            terminal,
            static_cast<unsigned long long>(frame_checksum),
            buffers ? "buffer" : "framebuffer",
            finish_after_update ? "yes" : "no");
        report("update wall ms", [](const TailSample &s) { return s.update_wall; });
        report("update CPU ms", [](const TailSample &s) { return s.update_cpu; });
        if (finish_after_update) {
            report(
                "post-update glFinish wall ms", [](const TailSample &s) { return s.finish_wall; });
            report("post-update glFinish CPU ms", [](const TailSample &s) { return s.finish_cpu; });
        }
        report("render submission wall ms", [](const TailSample &s) { return s.render_wall; });
        report("render submission CPU ms", [](const TailSample &s) { return s.render_cpu; });
        report("uploaded bytes/frame", [](const TailSample &s) { return double(s.upload); });
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &color);
        glDeleteFramebuffers(1, &scratchFbo);
        glDeleteTextures(1, &scratchColor);
    }
    std::array<std::uint64_t, 2> visual_continuation_scope(s::Program &program,
        GLuint pkg_fbo,
        GLuint pkg,
        bool depth_required = false,
        bool reject_without_proof = false) {
        std::string error;
        // The production visual consumer must handle a zero-length upload before
        // a later scoped record produces a nonempty vertex prefix.
        {
            s::Instance visual;
            require(visual.initialize_continuation(program, 1, CANVAS_W, CANVAS_H, error), error);
            s::Target visual_target{pkg_fbo, pkg, CANVAS_W, CANVAS_H};
            visual_target.clear_before_render = true;
            HyprimateContinuationScreenV1 screen{1, 0, DT, CANVAS_W, CANVAS_H, {0, 0}};
            const HyprimateContinuationOutputV1 output{{0, 0, 960, 640}, 1, 11, 0, 1};
            HyprimateContinuationFrameResultV1 result{};
            std::array<HyprimateContinuationDrawV1, 1> draws{};
            const auto emptyUploadBytes = visual.statistics().upload_bytes;
            const auto initialAllocations = visual.statistics().allocations;
            const auto initialBytes = visual.statistics().allocated_bytes;
            const bool emptyUpdated =
                visual.update_continuation(screen, output, {}, visual_target, result, draws, error);
            require(emptyUpdated, "empty visual update: " + error);
            require(visual.statistics().allocations == initialAllocations,
                "update-only scratch allocated an output depth group");
            require(result.status == HYPRIMATE_CONTINUATION_COMPLETE && result.draw_count == 0,
                "empty visual prefix produced a draw");
            require(visual.statistics().upload_bytes == emptyUploadBytes,
                "empty visual prefix uploaded bytes");
            require(visual.accept_continuation(screen.tick), "empty visual candidate acceptance");

            BurnGroundRecord record{};
            record.event = HYPRIMATE_CLOSE;
            record.seed_lo = 71;
            record.flags = HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | HYPRIMATE_WINDOW_DYING;
            record.capture[0] = 100;
            record.capture[1] = 100;
            record.capture[2] = 250;
            record.capture[3] = 190;
            record.progress = .6F;
            record.sample_s = DT;
            record.elapsed_s = DT;
            record.variation = .7F;
            record.front_width = .055F;
            record.fragment_density = .55F;
            record.smoke_density = .22F;
            record.ember_density = .65F;
            record.wind_strength = 100;
            record.gravity_strength = 300;
            record.scorch_lifetime = 1.4F;
            record.healing_duration = 1.8F;
            const s::ContinuationInput input{71, .6F, 11, std::as_bytes(std::span(&record, 1))};
            screen.tick = 2;
            screen.elapsed_s = DT;
            const bool nonemptyUpdated = visual.update_continuation(
                screen, output, std::span(&input, 1), visual_target, result, draws, error);
            require(nonemptyUpdated, "nonempty visual update: " + error);
            require(visual.statistics().allocations == initialAllocations,
                "update-only scratch allocated an output depth group");
            require(result.status == HYPRIMATE_CONTINUATION_RUNNING && result.draw_count == 1 &&
                        draws[0].count > 0 &&
                        draws[0].placement == HYPRIMATE_CONTINUATION_POST_WALLPAPER,
                "scoped visual record did not produce a draw");
            require(visual.statistics().upload_bytes > emptyUploadBytes,
                "nonempty visual prefix was not uploaded");
            if (depth_required && reject_without_proof) {
                const auto before = pixels(pkg_fbo);
                const bool rendered = visual.render_continuation(0, visual_target, error);
                require(!rendered && !error.empty(),
                    "depthful continuation accepted an unproven output");
                require(
                    pixels(pkg_fbo) == before, "rejected depthful continuation changed the target");
                return {initialAllocations, initialBytes};
            }
            if (depth_required)
                visual_target.private_output =
                    s::PrivateOutput{CANVAS_W, CANVAS_H, CANVAS_W * CANVAS_H * 4};
            const bool rendered = visual.render_continuation(0, visual_target, error);
            require(rendered, "visual draw: " + error);
            if (!depth_required)
                require(visual.statistics().allocations == initialAllocations,
                    "depth-free continuation allocated an unselected output depth group");
            const auto visualPixels = pixels(pkg_fbo);
            bool visible = false;
            for (std::size_t p = 3; p < visualPixels.size(); p += 4)
                visible |= visualPixels[p] != 0;
            const auto &clip = draws[0].clip;
            for (unsigned y = 0; y < CANVAS_H; ++y)
                for (unsigned x = 0; x < CANVAS_W; ++x)
                    if (x < clip[0] || y < clip[1] || x >= clip[0] + clip[2] ||
                        y >= clip[1] + clip[3])
                        require(visualPixels[((CANVAS_H - 1 - y) * CANVAS_W + x) * 4 + 3] == 0,
                            "visual ground escaped its draw clip");
            require(visible, "scoped visual draw was transparent");
            // Scene coordinates start at the top; glReadPixels rows start at the bottom.
            // Compare the capture's upper scene band with its reflection across the output.
            std::uint64_t upper_alpha = 0, reflected_alpha = 0;
            for (unsigned scene_y = 32; scene_y < 120; ++scene_y)
                for (unsigned x = 40; x < 140; ++x) {
                    upper_alpha += visualPixels[((CANVAS_H - 1 - scene_y) * CANVAS_W + x) * 4 + 3];
                    reflected_alpha += visualPixels[(scene_y * CANVAS_W + x) * 4 + 3];
                }
            require(upper_alpha > reflected_alpha, "visual ground was reflected vertically");
            require(visual.accept_continuation(screen.tick), "visual candidate acceptance");
            return {initialAllocations, initialBytes};
        }
    }

    void continuation_depth_scope_only(s::Program &program) {
        const auto color = texture(CANVAS_W, CANVAS_H), fbo = framebuffer(color);
        const auto baseline = visual_continuation_scope(program, fbo, color);
        auto variant = program.package();
        auto const ground = std::find_if(variant.passes.begin(),
            variant.passes.end(),
            [](const s::Pass &pass) { return pass.name == "ground_field"; });
        require(ground != variant.passes.end(), "missing ground continuation pass");
        ground->depth_test = s::DepthTest::LessEqual;
        ground->depth_attachment = s::DepthAttachmentOptions{"unselected_ground_depth", true, true};
        auto values = s::parameter_values(variant);
        std::string error;
        require(bool(values), "continuation depth variant values missing");
        s::Program other_depth;
        const bool initialized =
            other_depth.initialize_window(variant, *values, error, eglGetProcAddress);
        require(initialized, "unselected continuation depth program: " + error);
        const auto unselected = visual_continuation_scope(other_depth, fbo, color);
        require(unselected == baseline,
            "unselected continuation depth group consumed instance storage");
        auto const visual = std::find_if(variant.passes.begin(),
            variant.passes.end(),
            [](const s::Pass &pass) { return pass.name == "visual_field"; });
        require(visual != variant.passes.end(), "missing visual continuation pass");
        visual->depth_test = s::DepthTest::LessEqual;
        visual->depth_attachment = s::DepthAttachmentOptions{"selected_visual_depth", true, true};
        s::Program visual_depth;
        const bool depthInitialized =
            visual_depth.initialize_window(std::move(variant), *values, error, eglGetProcAddress);
        require(depthInitialized, "selected continuation depth program: " + error);
        visual_continuation_scope(visual_depth, fbo, color, true, true);
        visual_continuation_scope(visual_depth, fbo, color, true, false);
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &color);
    }

}  // namespace
int main(int argc, char **argv) try {
    const std::span<char *const> args(argv, static_cast<std::size_t>(argc));
    const bool scopeOnly =
        (argc == 3 || argc == 4) && std::string_view(args[2]) == "--continuation-depth-scope-only";
    const bool es30 = (argc == 3 && std::string_view(args[2]) == "--require-es30") ||
                      (scopeOnly && argc == 4 && std::string_view(args[3]) == "--require-es30");
    const bool tail = argc >= 3 && std::string_view(args[2]) == "--tail-cost";
    const bool seedOnly = argc == 3 && std::string_view(args[2]).starts_with("--seed=");
    bool valid_seed = true;
    if (seedOnly) {
        const std::string text(
            std::string_view(args[2]).substr(std::string_view("--seed=").size()));
        char *end = nullptr;
        const auto parsed = std::strtoull(text.c_str(), &end, 0);
        valid_seed = end != text.c_str() && *end == '\0' && parsed != 0;
        if (valid_seed) replay_seed = parsed;
    }
    bool buffers = false, finish_after_update = false, update_set = false, seed_set = seedOnly;
    std::string_view render_node;
    bool valid = argc == 2 || es30 || tail || (scopeOnly && argc == 3) || (seedOnly && valid_seed);
    for (int i = 3; tail && valid && i < argc; ++i) {
        const std::string_view flag = args[i];
        if (flag == "--tail-finish-after-update" && !finish_after_update) {
            finish_after_update = true;
        } else if (flag.starts_with("--tail-update=") && !update_set) {
            const auto mode = flag.substr(std::string_view("--tail-update=").size());
            valid = mode == "buffer" || mode == "framebuffer";
            buffers = mode == "buffer";
            update_set = true;
        } else if (flag.starts_with("--seed=") && !seed_set) {
            const std::string text(flag.substr(std::string_view("--seed=").size()));
            char *end = nullptr;
            const auto parsed = std::strtoull(text.c_str(), &end, 0);
            valid = end != text.c_str() && *end == '\0' && parsed != 0;
            if (valid) replay_seed = parsed;
            seed_set = true;
        } else if (flag.starts_with("--tail-render-node=") && render_node.empty()) {
            render_node = flag.substr(std::string_view("--tail-render-node=").size());
            valid = render_node.starts_with("/dev/dri/renderD");
        } else
            valid = false;
    }
    if (!valid) {
        std::fprintf(stderr,
            "usage: %s effect.json [--seed=0x...] [--require-es30 | --tail-cost "
            "[--tail-update=framebuffer|buffer] [--tail-finish-after-update] "
            "[--tail-render-node=/dev/dri/renderDNNN] | --continuation-depth-scope-only "
            "[--require-es30]]\n",
            argv[0]);
        return 2;
    }
    std::optional<gl_harness::CContext> default_context;
    std::optional<hyprimate::compute::fixture::DrmEglContext> exact_context;
    if (render_node.empty()) {
        default_context.emplace(tail ? 1280 : CANVAS_W, tail ? 960 : CANVAS_H);
        if (!default_context->valid()) return 77;
    } else {
        exact_context.emplace(render_node, 1280, 960);
        require(exact_context->valid(), "could not create context on requested EGL device");
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (es30 && (major != 3 || minor != 0)) return 77;
    if (exact_context) {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        const std::string_view name = renderer ? renderer : "";
        require(renderer && version && major >= 3 && name.find("llvmpipe") == name.npos &&
                    name.find("softpipe") == name.npos && name.find("SwiftShader") == name.npos,
            "timing requires a hardware GLES 3 context on the requested device");
        std::fprintf(stderr,
            "Tail device: node=%.*s renderer=%s version=%s\n",
            int(render_node.size()),
            render_node.data(),
            renderer,
            version);
    }
    auto loaded = s::load_package(args[1]);
    require(bool(loaded), loaded ? "" : loaded.error());
    require(loaded->supports(s::Event::Open) && loaded->supports(s::Event::Close) &&
                loaded->supports(s::Event::Move) && loaded->supports(s::Event::Resize),
        "Burn events missing");
    require(loaded->window_lifecycle && loaded->window_lifecycle->settle_open_fade,
        "opening fade settlement missing");
    auto defaults = s::parameter_values(*loaded);
    require(bool(defaults), defaults ? "" : defaults.error());
    s::Program program;
    std::string error;
    require(
        program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress), error);
    if (tail) {
        tail_cost(program, error, buffers, finish_after_update);
        return 0;
    }
    if (scopeOnly) {
        continuation_depth_scope_only(program);
        return 0;
    }
    const auto parameterIndex = [&](std::string_view name) {
        const auto &parameters = program.package().parameters;
        const auto it = std::find_if(
            parameters.begin(), parameters.end(), [&](const auto &p) { return p.name == name; });
        require(it != parameters.end(), "missing parameter: " + std::string(name));
        return static_cast<std::size_t>(it - parameters.begin());
    };
    const auto scorchIndex = parameterIndex("scorch_opacity");
    require((*defaults)[scorchIndex].numbers[0] == 0, "default window scorch must be disabled");
    auto native_values = *defaults;
    native_values[parameterIndex("opening_rim")].numbers[0] = 0;
    auto rim_values = *defaults;
    rim_values[parameterIndex("ember_density")].numbers[0] = 0;
    rim_values[parameterIndex("fragment_density")].numbers[0] = 0;
    std::vector<unsigned char> image(WIDTH * HEIGHT * 4);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x) {
            const unsigned i = (y * WIDTH + x) * 4, alpha = 48 + (x * 7 + y * 11) % 208;
            image[i] = static_cast<unsigned char>((25 + 2 * x) * alpha / 255);
            image[i + 1] = static_cast<unsigned char>((20 + 3 * y) * alpha / 255);
            image[i + 2] = static_cast<unsigned char>((35 + x + y) * alpha / 255);
            image[i + 3] = static_cast<unsigned char>(alpha);
        }
    const GLuint src = texture(WIDTH, HEIGHT, image.data()), pkg = texture(CANVAS_W, CANVAS_H),
                 ref = texture(CANVAS_W, CANVAS_H);
    const GLuint pkgFbo = framebuffer(pkg), refFbo = framebuffer(ref);
    const GLuint nativeProgram =
        gl_harness::build_program(burn_shader::vertex(), burn_shader::fragment());
    require(nativeProgram != 0, "native shader compile failed");
    CBurnMaterial material;
    require(material.initialize(nativeProgram), "native material initialization failed");
    const SBurnTarget placement{.canvas = {CANVAS_W, CANVAS_H},
        .origin = {0, 0},
        .source = {144, 96, WIDTH, HEIGHT},
        .texture_origin = {144, 96},
        .texture_size = {WIDTH, HEIGHT},
        .alpha = 1,
        .output_top_first = true};
    const s::Source source{src, WIDTH, HEIGHT};
    s::Source isolated = source;
    isolated.snapshot_sampling =
        s::IsolatedSnapshotSampling{{static_cast<GLint>(WIDTH + 8), static_cast<GLint>(HEIGHT + 8)},
            {4, 4},
            {4, 4, static_cast<float>(WIDTH), static_cast<float>(HEIGHT)}};
    s::Target target{pkgFbo, pkg, CANVAS_W, CANVAS_H};
    target.domain = {-1.5F, -1.5F, 4, 4};
    target.clear_before_render = true;
    target.private_output = s::PrivateOutput{CANVAS_W, CANVAS_H, CANVAS_W * CANVAS_H * 4};
    s::Instance instance;
    require(instance.initialize(program, WIDTH, HEIGHT, error), error);
    s::Instance default_open;
    require(default_open.initialize(program, WIDTH, HEIGHT, error), error);
    s::Instance rim_open;
    require(rim_open.initialize(program, WIDTH, HEIGHT, error), error);
    instance.profile_wasm(true);
    hyprimate::BurnParams params;
    params.duration = DURATION;
    params.curl = static_cast<float>(.8);
    params.ember_density = static_cast<float>(.65);
    params.fragment_density = static_cast<float>(.55);
    params.variation = static_cast<float>(.7);
    hyprimate::BurnSimulation native;
    native.open(CAPTURE, params, replay_seed);
    unsigned compared = 0, complete = 0;
    bool particles = false, opening_rim = false, open_rounding_checked = false,
         open_debris_rounding_checked = false;
    std::array<float, 2> open_rim_progress_samples{};
    unsigned open_rim_probe_count = 0;
    for (unsigned tick = 1; tick < 300; ++tick) {
        auto wire = observation(tick);
        native.advance(DT, CAPTURE);
        HyprimateWindowStepResultV1 step{};
        const bool observed = instance.observe_window(wire, native_values, step, error);
        require(observed, "observe tick " + std::to_string(tick) + ": " + error);
        HyprimateWindowStepResultV1 default_step{};
        const bool defaultObserved =
            default_open.observe_window(wire, *defaults, default_step, error);
        require(
            defaultObserved, "default open observe tick " + std::to_string(tick) + ": " + error);
        HyprimateWindowStepResultV1 rim_step{};
        require(rim_open.observe_window(wire, rim_values, rim_step, error),
            "Open rim probe observe tick " + std::to_string(tick) + ": " + error);
        require(default_step.status == step.status && default_step.action == step.action,
            "opening rim changed lifecycle");
        require(
            step.status == (native.active() ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
            "handoff tick differs");
        require(step.action == (tick == 1 ? HYPRIMATE_WINDOW_DRIVE : HYPRIMATE_WINDOW_ACTION_NONE),
            "body action differs");
        if (!native.active()) {
            complete = tick;
            break;
        }
        wire.phase = HYPRIMATE_WINDOW_PROJECT;
        wire.delta_s = 0;
        s::Frame const frame{.tick = tick,
            .seed = replay_seed,
            .event = s::Event::Open,
            .elapsed = float(tick * DT),
            .duration = float(DURATION),
            .width = WIDTH,
            .height = HEIGHT,
            .scale = 1};
        require(instance.project_window(wire, frame, error), "project: " + error);
        auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
        require(pose && pose->tick == tick, "staged pose");
        auto bounds = native.bounds();
        bounds.x -= CAPTURE.x;
        bounds.y -= CAPTURE.y;
        const std::array expected{bounds.x, bounds.y, bounds.w, bounds.h};
        for (unsigned i = 0; i < 4; ++i)
            require(std::abs(pose->pose.bounds[i] - expected[i]) < .002, "native bounds differ");
        if (tick == 1)
            require(!instance.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
                "uncommitted replay admitted");
        require(instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
            "render: " + error);
        const auto gpu = instance.statistics().upload_bytes;
        const auto calls = instance.wasm_statistics().host_calls;
        auto actual = pixels(pkgFbo);
        require(material.draw(native, placement, src, refFbo), "native material draw");
        auto reference = pixels(refFbo);
        compare(reference, actual, tick);
        ++compared;
        particles |= !native.particles().empty();
        require(instance.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
            "committed replay: " + error);
        require(instance.statistics().upload_bytes == gpu &&
                    instance.wasm_statistics().host_calls == calls,
            "replay mutated guest or uploaded data");
        compare(actual, pixels(pkgFbo), tick);
        if (!open_rounding_checked || !open_debris_rounding_checked) {
            const auto edge = (std::size_t(99) * CANVAS_W + 147) * 4;
            const auto srcEdge = (std::size_t(3) * WIDTH + 3) * 4;
            const auto center = (std::size_t(96 + HEIGHT / 2) * CANVAS_W + 144 + WIDTH / 2) * 4 + 3;
            const bool debrisOnEdge =
                !native.particles().empty() &&
                (std::abs(int(actual[edge]) - int(image[srcEdge])) > 16 ||
                    std::abs(int(actual[edge + 1]) - int(image[srcEdge + 1])) > 16 ||
                    std::abs(int(actual[edge + 2]) - int(image[srcEdge + 2])) > 16 ||
                    std::abs(int(actual[edge + 3]) - int(image[srcEdge + 3])) > 16);
            if ((!open_rounding_checked || debrisOnEdge) && actual[edge + 3] > 16 &&
                actual[center] > 16) {
                const bool checked = check_rounded_replay(instance,
                    source,
                    target,
                    tick,
                    error,
                    actual,
                    CANVAS_W,
                    CANVAS_H,
                    144,
                    96,
                    WIDTH,
                    HEIGHT,
                    [](s::Target &candidate, float radius, float power) {
                        candidate.window_rounding = radius;
                        candidate.window_rounding_power = power;
                    });
                if (!open_rounding_checked) open_rounding_checked = checked;
                if (debrisOnEdge) open_debris_rounding_checked = checked;
            }
        }
        require(!instance.render_window(source, target, s::WindowDrawMode::Replay, tick + 1, error),
            "wrong-tick replay admitted");
        require(default_open.project_window(wire, frame, error), "default open project: " + error);
        require(default_open.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
            "default open render: " + error);
        const auto warm = pixels(pkgFbo);
        if (rim_step.status == HYPRIMATE_WINDOW_DRAW) {
            require(
                rim_open.project_window(wire, frame, error), "Open rim probe project: " + error);
            require(rim_open.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "Open rim probe render: " + error);
            const auto rimImage = pixels(pkgFbo);
            if (open_rim_probe_count < open_rim_progress_samples.size() &&
                check_open_rim_rounding(rim_open, source, target, tick, error, rimImage, reference))
                open_rim_progress_samples[open_rim_probe_count++] =
                    static_cast<float>(native.front().progress);
        }
        for (unsigned y = 96; y < 96 + HEIGHT; ++y)
            for (unsigned x = 144; x < 144 + WIDTH; ++x) {
                const auto p = (y * CANVAS_W + x) * 4;
                opening_rim |= reference[p + 3] == 0 && warm[p + 3] > 3 &&
                               warm[p] > warm[p + 1] + 2 && warm[p + 1] > warm[p + 2] + 1;
            }
    }
    require(open_rounding_checked, "opening never exposed the rounded-corner regression probe");
    require(compared > 96 && particles && complete > 96, "opening or debris handoff not exercised");
    require(opening_rim, "default opening lacks an orange rim outside the revealed client shape");
    require(
        open_rim_probe_count == 2 && open_rim_progress_samples[1] > open_rim_progress_samples[0],
        "Open rim rounding was not verified at two distinct progress points");
    require(native.front().progress == 1 && native.particles().empty(),
        "native handoff is not settled");
    require(material.draw(native, placement, src, refFbo), "native settled draw");
    const auto settled = pixels(refFbo);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x)
            for (unsigned c = 0; c < 4; ++c)
                require(std::abs(int(settled[((y + 96) * CANVAS_W + x + 144) * 4 + c]) -
                                 int(image[(y * WIDTH + x) * 4 + c])) <= 1,
                    "settled material is not the exact source handoff");
    s::Instance unsupported;
    require(unsupported.initialize(program, WIDTH, HEIGHT, error), error);
    auto invalid = observation(1);
    invalid.scale = 1.5;
    invalid.capture[0] += .25;
    invalid.rest_capture[0] += .25;
    HyprimateWindowStepResultV1 rejected{};
    require(!unsupported.observe_window(invalid, *defaults, rejected, error),
        "nonaligned Open capture was accepted");
    // Device-aligned logical fractional placement with real 1.5x source pixels.
    // The clipped case models the host's transparent-padded authorized crop.
    {
        constexpr unsigned pw = 144, ph = 96, cut = 24;
        const Box scaledCapture{200.0 + 2.0 / 3.0, 180.0 + 2.0 / 3.0, WIDTH, HEIGHT};
        std::vector<unsigned char> scaled_pixels(pw * ph * 4);
        for (unsigned y = 0; y < ph; ++y)
            for (unsigned x = 0; x < pw; ++x)
                std::copy_n(image.data() + ((y % HEIGHT) * WIDTH + x % WIDTH) * 4,
                    4,
                    scaled_pixels.data() + (y * pw + x) * 4);
        auto clipped_pixels = scaled_pixels;
        for (unsigned y = 0; y < ph; ++y)
            std::fill_n(clipped_pixels.data() + y * pw * 4, cut * 4, 0);
        const GLuint fullTexture = texture(pw, ph, scaled_pixels.data());
        const GLuint clippedTexture = texture(pw, ph, clipped_pixels.data());
        const SBurnTarget scaledPlacement{.canvas = {CANVAS_W, CANVAS_H},
            .origin = {0, 0},
            .source = {144, 96, pw, ph},
            .texture_origin = {144, 96},
            .texture_size = {pw, ph},
            .alpha = 1,
            .output_top_first = true};
        auto scaled_target = target;
        scaled_target.domain = {-1.F, -1.F, float(CANVAS_W) / pw, float(CANVAS_H) / ph};
        for (const bool closing : {false, true})
            for (const bool clipped : {false, true}) {
                if (clipped && !closing) continue;
                s::Instance subject;
                require(subject.initialize(program, pw, ph, error), error);
                hyprimate::BurnSimulation expected;
                if (closing)
                    expected.close(scaledCapture, params, replay_seed);
                else
                    expected.open(scaledCapture, params, replay_seed);
                const GLuint input = clipped ? clippedTexture : fullTexture;
                const s::Source scaledSource{input, pw, ph};
                for (unsigned tick = 1; tick <= 48; ++tick) {
                    auto wire = observation(tick);
                    wire.scale = 1.5;
                    if (closing) {
                        wire.event = HYPRIMATE_CLOSE;
                        wire.flags |= HYPRIMATE_WINDOW_DYING;
                    }
                    put(wire.body, scaledCapture);
                    put(wire.capture, scaledCapture);
                    put(wire.goal_body, scaledCapture);
                    put(wire.rest_capture, scaledCapture);
                    expected.advance(DT, scaledCapture);
                    HyprimateWindowStepResultV1 step{};
                    require(subject.observe_window(wire, native_values, step, error),
                        "scaled observe: " + error);
                    require(step.status == HYPRIMATE_WINDOW_DRAW, "scaled fixture ended early");
                    if (tick != 16 && tick != 48) continue;
                    wire.phase = HYPRIMATE_WINDOW_PROJECT;
                    wire.delta_s = 0;
                    s::Frame const frame{.tick = tick,
                        .seed = replay_seed,
                        .event = closing ? s::Event::Close : s::Event::Open,
                        .elapsed = float(tick * DT),
                        .duration = float(DURATION),
                        .width = WIDTH,
                        .height = HEIGHT,
                        .scale = 1.5F};
                    require(subject.project_window(wire, frame, error), "scaled project: " + error);
                    require(subject.render_window(
                                scaledSource, scaled_target, s::WindowDrawMode::Owner, tick, error),
                        "scaled render: " + error);
                    const auto actual = pixels(pkgFbo);
                    require(
                        std::any_of(actual.begin(), actual.end(), [](auto c) { return c != 0; }),
                        "scaled fixture was invisible");
                    require(material.draw(expected, scaledPlacement, input, refFbo),
                        "scaled native draw");
                    compare(pixels(refFbo), actual, tick);
                    if (!clipped) {
                        auto snapshot = scaledSource;
                        snapshot.snapshot_sampling =
                            s::IsolatedSnapshotSampling{{pw + 8, ph + 8}, {4, 4}, {4, 4, pw, ph}};
                        require(
                            subject.render_window(
                                snapshot, scaled_target, s::WindowDrawMode::Replay, tick, error),
                            "scaled snapshot replay: " + error);
                        compare(actual, pixels(pkgFbo), tick);
                    }
                }
            }
        glDeleteTextures(1, &fullTexture);
        glDeleteTextures(1, &clippedTexture);
    }
    const auto consumeIndex = parameterIndex("consume");
    const auto directionIndex = parameterIndex("debris_direction");
    unsigned close_compared = 0;
    bool close_rounding_checked = false;
    for (unsigned mode = 0; mode < 2; ++mode)
        for (unsigned direction = 0; direction < 4; ++direction) {
            auto values = native_values;
            values[consumeIndex].integer = static_cast<int>(mode);
            values[directionIndex].integer = static_cast<int>(direction);
            auto close_params = params;
            close_params.consume = mode != 0;
            close_params.direction = static_cast<hyprimate::BurnDirection>(direction);
            hyprimate::BurnSimulation expected;
            expected.close(CAPTURE, close_params, replay_seed);
            s::Instance closing;
            require(closing.initialize(program, WIDTH, HEIGHT, error), error);
            bool saw_fragments = false;
            unsigned terminal = 0;
            for (unsigned tick = 1; tick < 700; ++tick) {
                auto wire = observation(tick);
                wire.event = HYPRIMATE_CLOSE;
                wire.flags |= HYPRIMATE_WINDOW_DYING;
                expected.advance(DT, CAPTURE);
                HyprimateWindowStepResultV1 step{};
                require(
                    closing.observe_window(wire, values, step, error), "close observe: " + error);
                require(step.status ==
                            (expected.active() ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
                    "close completion differs");
                require(step.action == HYPRIMATE_WINDOW_ACTION_NONE, "close drove body");
                if (!expected.active()) {
                    terminal = tick;
                    break;
                }
                wire.phase = HYPRIMATE_WINDOW_PROJECT;
                wire.delta_s = 0;
                s::Frame const frame{.tick = tick,
                    .seed = replay_seed,
                    .event = s::Event::Close,
                    .elapsed = float(tick * DT),
                    .duration = float(DURATION),
                    .width = WIDTH,
                    .height = HEIGHT,
                    .scale = 1};
                require(closing.project_window(wire, frame, error), "close project: " + error);
                const auto *pose = closing.window_pose(s::WindowPoseSelection::Staged);
                require(pose && pose->tick == tick, "close staged pose");
                auto b = expected.bounds();
                const double right = std::min(b.x + b.w, 1280.0),
                             bottom = std::min(b.y + b.h, 960.0);
                b.x = std::max(b.x, 0.0);
                b.y = std::max(b.y, 0.0);
                b.w = std::max(0.0, right - b.x);
                b.h = std::max(0.0, bottom - b.y);
                const std::array bounds{b.x - CAPTURE.x, b.y - CAPTURE.y, b.w, b.h};
                for (unsigned i = 0; i < 4; ++i)
                    require(std::abs(pose->pose.bounds[i] - bounds[i]) < .002,
                        "close native bounds differ");
                const auto beforeUpload = closing.statistics().upload_bytes;
                require(
                    closing.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "close render: " + error);
                const auto actual = pixels(pkgFbo);
                require(material.draw(expected, placement, src, refFbo), "native close draw");
                compare(pixels(refFbo), actual, tick);
                ++close_compared;
                saw_fragments |= !expected.fragments().empty();
                require(expected.front().progress >= 0 && expected.front().progress <= 1,
                    "invalid native close front");
                const auto uploads = closing.statistics().upload_bytes,
                           calls = closing.wasm_statistics().host_calls;
                require(
                    closing.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
                    "close replay: " + error);
                if (mode == 0 && direction == 0 && tick == 48)
                    std::printf(
                        "Close tick %u upload bytes: owner=%llu replay=%llu (same retained "
                        "projection)\n",
                        tick,
                        static_cast<unsigned long long>(uploads - beforeUpload),
                        static_cast<unsigned long long>(
                            closing.statistics().upload_bytes - uploads));
                require(closing.statistics().upload_bytes == uploads &&
                            closing.wasm_statistics().host_calls == calls,
                    "close replay mutated guest or uploaded");
                compare(actual, pixels(pkgFbo), tick);
                if (!close_rounding_checked && mode == 0 && direction == 0) {
                    const auto edge = (std::size_t(99) * CANVAS_W + 147) * 4 + 3;
                    const auto center =
                        (std::size_t(96 + HEIGHT / 2) * CANVAS_W + 144 + WIDTH / 2) * 4 + 3;
                    if (actual[edge] > 16 && actual[center] > 16) {
                        close_rounding_checked = check_rounded_replay(closing,
                            source,
                            target,
                            tick,
                            error,
                            actual,
                            CANVAS_W,
                            CANVAS_H,
                            144,
                            96,
                            WIDTH,
                            HEIGHT,
                            [](s::Target &candidate, float radius, float power) {
                                candidate.window_rounding = radius;
                                candidate.window_rounding_power = power;
                            });
                    }
                }
                if (tick == 48) {
                    require(closing.render_window(
                                isolated, target, s::WindowDrawMode::Replay, tick, error),
                        "isolated crop replay: " + error);
                    compare(actual, pixels(pkgFbo), tick);
                }
            }
            const auto smallCloseCase =
                " mode=" + std::to_string(mode) + " direction=" + std::to_string(direction);
            require(terminal >= 96, "close did not complete at native terminal" + smallCloseCase);
            // This 96x64 crop cannot accrue even one fragment emission credit at
            // default density, including curl's lower 6000-pixel divisor.
            require(!saw_fragments,
                "small native close unexpectedly emitted fragments" + smallCloseCase);
            require(expected.front().progress == 0 && expected.fragments().empty() &&
                        expected.particles().empty(),
                "close completed with visible model");
            require(material.draw(expected, placement, src, refFbo), "native close terminal draw");
            const auto terminalPixels = pixels(refFbo);
            require(std::all_of(terminalPixels.begin(),
                        terminalPixels.end(),
                        [](unsigned char c) { return c == 0; }),
                "close terminal is not transparent");
        }
    require(close_rounding_checked, "closing never exposed the rounded-corner regression probe");
    // Default density on the small crop is intentionally too low to emit a
    // flake. Exercise the same material with a larger crop and the supported
    // maximum densities, retaining separate coverage for every close direction.
    {
        constexpr unsigned largeWidth = 384, largeHeight = 256, largeCanvasWidth = 768,
                           largeCanvasHeight = 512;
        constexpr Box capture{200, 180, largeWidth, largeHeight};
        std::vector<unsigned char> large_image(largeWidth * largeHeight * 4);
        for (unsigned y = 0; y < largeHeight; ++y)
            for (unsigned x = 0; x < largeWidth; ++x)
                std::copy_n(image.data() + ((y % HEIGHT) * WIDTH + x % WIDTH) * 4,
                    4,
                    large_image.data() + (y * largeWidth + x) * 4);
        const GLuint largeSrc = texture(largeWidth, largeHeight, large_image.data());
        const GLuint largePkg = texture(largeCanvasWidth, largeCanvasHeight),
                     largeRef = texture(largeCanvasWidth, largeCanvasHeight);
        const GLuint largePkgFbo = framebuffer(largePkg), largeRefFbo = framebuffer(largeRef);
        const s::Source largeSource{largeSrc, largeWidth, largeHeight};
        s::Target large_target{largePkgFbo, largePkg, largeCanvasWidth, largeCanvasHeight};
        large_target.domain = {-.5F, -.5F, 2, 2};
        large_target.clear_before_render = true;
        large_target.private_output = s::PrivateOutput{
            largeCanvasWidth, largeCanvasHeight, largeCanvasWidth * largeCanvasHeight * 4};
        const SBurnTarget largePlacement{.canvas = {largeCanvasWidth, largeCanvasHeight},
            .origin = {0, 0},
            .source = {largeWidth / 2, largeHeight / 2, largeWidth, largeHeight},
            .texture_origin = {largeWidth / 2, largeHeight / 2},
            .texture_size = {largeWidth, largeHeight},
            .alpha = 1,
            .output_top_first = true};
        const auto readLarge = [&](GLuint fbo) {
            std::vector<unsigned char> out(largeCanvasWidth * largeCanvasHeight * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glReadPixels(
                0, 0, largeCanvasWidth, largeCanvasHeight, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
            return out;
        };
        bool escaped_debris_rounding_checked = false;
        for (unsigned mode = 0; mode < 2; ++mode)
            for (unsigned direction = 0; direction < 4; ++direction) {
                auto values = native_values;
                values[consumeIndex].integer = static_cast<int>(mode);
                values[directionIndex].integer = static_cast<int>(direction);
                values[parameterIndex("ember_density")].numbers[0] = 2;
                values[parameterIndex("fragment_density")].numbers[0] = 2;
                auto close_params = params;
                close_params.consume = mode != 0;
                close_params.direction = static_cast<hyprimate::BurnDirection>(direction);
                close_params.ember_density = 2;
                close_params.fragment_density = 2;
                hyprimate::BurnSimulation expected;
                expected.close(capture, close_params, replay_seed);
                s::Instance closing;
                require(closing.initialize(program, largeWidth, largeHeight, error), error);
                s::Instance veiled_tail;
                const bool checkTailVeil = mode == 0 && direction == 0;
                auto veil_values = values;
                veil_values[scorchIndex].numbers[0] = .22;
                if (checkTailVeil)
                    require(veiled_tail.initialize(program, largeWidth, largeHeight, error), error);
                bool checked_tail_veil = false;
                bool compared_aged = false, compared_child = false, compared_tail = false,
                     terminal = false;
                for (unsigned tick = 1; tick < 700; ++tick) {
                    auto wire = observation(tick);
                    wire.event = HYPRIMATE_CLOSE;
                    wire.flags |= HYPRIMATE_WINDOW_DYING;
                    put(wire.body, capture);
                    put(wire.capture, capture);
                    put(wire.goal_body, capture);
                    put(wire.rest_capture, capture);
                    expected.advance(DT, capture);
                    HyprimateWindowStepResultV1 step{};
                    require(closing.observe_window(wire, values, step, error),
                        "large close observe: " + error);
                    if (checkTailVeil) {
                        HyprimateWindowStepResultV1 veil_step{};
                        require(veiled_tail.observe_window(wire, veil_values, veil_step, error),
                            "large veil observe: " + error);
                        require(
                            veil_step.status == step.status, "veil changed large close lifecycle");
                    }
                    require(step.status == (expected.active() ? HYPRIMATE_WINDOW_DRAW
                                                              : HYPRIMATE_WINDOW_COMPLETE),
                        "large close completion differs");
                    if (!expected.active()) {
                        terminal = true;
                        break;
                    }
                    const bool aged = std::any_of(expected.fragments().begin(),
                        expected.fragments().end(),
                        [](const auto &f) { return f.age >= .12; });
                    const bool child = std::any_of(expected.fragments().begin(),
                        expected.fragments().end(),
                        [](const auto &f) { return f.layer != 0; });
                    const bool tail = expected.front().progress == 0;
                    if ((!aged || compared_aged) && (!child || compared_child) &&
                        (!tail || compared_tail))
                        continue;
                    wire.phase = HYPRIMATE_WINDOW_PROJECT;
                    wire.delta_s = 0;
                    s::Frame const frame{.tick = tick,
                        .seed = replay_seed,
                        .event = s::Event::Close,
                        .elapsed = float(tick * DT),
                        .duration = float(DURATION),
                        .width = largeWidth,
                        .height = largeHeight,
                        .scale = 1};
                    require(closing.project_window(wire, frame, error),
                        "large close project: " + error);
                    require(closing.render_window(
                                largeSource, large_target, s::WindowDrawMode::Owner, tick, error),
                        "large close render: " + error);
                    if (checkTailVeil && tail && !checked_tail_veil) {
                        const auto clearPixels = readLarge(largePkgFbo);
                        require(veiled_tail.project_window(wire, frame, error),
                            "large tail veil project: " + error);
                        require(
                            veiled_tail.render_window(
                                largeSource, large_target, s::WindowDrawMode::Owner, tick, error),
                            "large tail veil render: " + error);
                        require(readLarge(largePkgFbo) == clearPixels,
                            "veil remained after the sheet was consumed");
                        std::size_t transparent = 0;
                        for (unsigned y = largeHeight / 2; y < largeHeight / 2 + largeHeight; ++y)
                            for (unsigned x = largeWidth / 2; x < largeWidth / 2 + largeWidth; ++x)
                                transparent +=
                                    clearPixels[(std::size_t(y) * largeCanvasWidth + x) * 4 + 3] ==
                                    0;
                        require(transparent > largeWidth * largeHeight / 2,
                            "consumed sheet did not become transparent");
                        checked_tail_veil = true;
                    }
                    if (!escaped_debris_rounding_checked && mode == 0 && direction == 0 && tail) {
                        const auto square = readLarge(largePkgFbo);
                        auto rounded = large_target;
                        rounded.window_rounding = 12;
                        rounded.window_rounding_power = 2;
                        require(closing.render_window(
                                    largeSource, rounded, s::WindowDrawMode::Replay, tick, error),
                            "rounded escaped-debris replay: " + error);
                        const auto masked = readLarge(largePkgFbo);
                        std::size_t visible = 0;
                        for (std::size_t p = 0; p < square.size(); p += 4) {
                            visible += square[p + 3] > 4;
                            for (unsigned c = 0; c < 4; ++c)
                                require(std::abs(int(square[p + c]) - int(masked[p + c])) <= 3,
                                    "rounded-window coverage clipped escaped Burn debris");
                        }
                        require(
                            visible > 0, "post-sheet debris fixture rendered no visible pixels");
                        escaped_debris_rounding_checked = true;
                    }
                    require(material.draw(expected, largePlacement, largeSrc, largeRefFbo),
                        "large native close draw");
                    compare(readLarge(largeRefFbo), readLarge(largePkgFbo), tick);
                    compared_aged |= aged;
                    compared_child |= child;
                    compared_tail |= tail;
                }
                const auto largeCloseCase =
                    " mode=" + std::to_string(mode) + " direction=" + std::to_string(direction);
                require(terminal, "large close did not terminate" + largeCloseCase);
                require(compared_aged, "no aged fragment was compared" + largeCloseCase);
                require(mode != 0 || compared_child,
                    "no subdivided curl fragment was compared" + largeCloseCase);
                require(compared_tail, "no post-sheet debris was compared" + largeCloseCase);
                require(!checkTailVeil || checked_tail_veil,
                    "large close did not compare the consumed-sheet veil");
            }
        require(escaped_debris_rounding_checked,
            "rounded mask never overlapped post-sheet debris replay");
        // A compositor capture may include decoration pixels around the real
        // client body. Exercise both a symmetric 2px inset and asymmetric margins.
        struct BodyCaptureFixture {
            unsigned width, height, capture_x, capture_y, left, top, right, bottom;
        };
        constexpr std::array<BodyCaptureFixture, 2> bodyCaptureFixtures{
            {{444, 304, 94, 94, 2, 2, 2, 2}, {450, 310, 90, 91, 6, 5, 4, 5}}};
        auto open_values = *defaults;
        const auto emberIndex = parameterIndex("ember_density");
        const auto fragmentIndex = parameterIndex("fragment_density");
        const auto smokeIndex = parameterIndex("smoke_density");
        require(open_values[emberIndex].numbers[0] > 0 &&
                    open_values[fragmentIndex].numbers[0] > 0 &&
                    open_values[smokeIndex].numbers[0] > 0,
            "default Open particle/smoke densities are not enabled");
        for (const auto &fixture : bodyCaptureFixtures) {
            const unsigned insetWidth = fixture.width, insetHeight = fixture.height,
                           insetCanvasWidth = 2 * insetWidth, insetCanvasHeight = 2 * insetHeight;
            const Box capture{static_cast<double>(fixture.capture_x),
                static_cast<double>(fixture.capture_y),
                static_cast<double>(insetWidth),
                static_cast<double>(insetHeight)};
            const Box body{capture.x + static_cast<double>(fixture.left),
                capture.y + static_cast<double>(fixture.top),
                static_cast<double>(insetWidth - fixture.left - fixture.right),
                static_cast<double>(insetHeight - fixture.top - fixture.bottom)};
            std::vector<unsigned char> capture_image(insetWidth * insetHeight * 4);
            for (unsigned y = 0; y < insetHeight; ++y)
                for (unsigned x = 0; x < insetWidth; ++x)
                    std::copy_n(image.data() + ((y % HEIGHT) * WIDTH + x % WIDTH) * 4,
                        4,
                        capture_image.data() + (y * insetWidth + x) * 4);
            const GLuint openSrc = texture(insetWidth, insetHeight, capture_image.data());
            const GLuint openPkg = texture(insetCanvasWidth, insetCanvasHeight);
            const GLuint openFbo = framebuffer(openPkg);
            const s::Source openSource{openSrc, insetWidth, insetHeight};
            s::Target open_target{openFbo, openPkg, insetCanvasWidth, insetCanvasHeight};
            open_target.domain = {-.5F, -.5F, 2, 2};
            open_target.clear_before_render = true;
            open_target.private_output = s::PrivateOutput{
                insetCanvasWidth, insetCanvasHeight, insetCanvasWidth * insetCanvasHeight * 4};
            const auto readOpen = [&]() {
                std::vector<unsigned char> out(insetCanvasWidth * insetCanvasHeight * 4);
                glBindFramebuffer(GL_FRAMEBUFFER, openFbo);
                glReadPixels(0,
                    0,
                    insetCanvasWidth,
                    insetCanvasHeight,
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    out.data());
                return out;
            };
            hyprimate::BurnSimulation expected_open;
            expected_open.open(capture, params, replay_seed);
            s::Instance opening;
            require(opening.initialize(program, insetWidth, insetHeight, error), error);
            std::array<float, 2> exterior_progress{};
            unsigned exterior_samples = 0;
            bool saw_capture_margin = false, saw_outside_capture = false;
            const unsigned captureX = insetWidth / 2, captureY = insetHeight / 2;
            const unsigned bodyX = captureX + fixture.left, bodyY = captureY + fixture.top;
            const unsigned bodyWidth = insetWidth - fixture.left - fixture.right;
            const unsigned bodyHeight = insetHeight - fixture.top - fixture.bottom;
            for (unsigned tick = 1; tick < 300 && exterior_samples < 2; ++tick) {
                auto wire = observation(tick);
                put(wire.body, body);
                put(wire.capture, capture);
                put(wire.goal_body, body);
                put(wire.rest_capture, capture);
                expected_open.advance(DT, capture);
                HyprimateWindowStepResultV1 step{};
                require(opening.observe_window(wire, open_values, step, error),
                    "inset Open observe: " + error);
                require(step.status == (expected_open.active() ? HYPRIMATE_WINDOW_DRAW
                                                               : HYPRIMATE_WINDOW_COMPLETE),
                    "inset Open completion differs");
                if (!expected_open.active()) break;
                wire.phase = HYPRIMATE_WINDOW_PROJECT;
                wire.delta_s = 0;
                s::Frame const frame{.tick = tick,
                    .seed = replay_seed,
                    .event = s::Event::Open,
                    .elapsed = float(tick * DT),
                    .duration = float(DURATION),
                    .width = static_cast<float>(insetWidth),
                    .height = static_cast<float>(insetHeight),
                    .scale = 1};
                require(opening.project_window(wire, frame, error), "inset Open project: " + error);
                require(opening.render_window(
                            openSource, open_target, s::WindowDrawMode::Owner, tick, error),
                    "inset Open owner render: " + error);
                const auto owner = readOpen();
                auto square_target = open_target;
                square_target.window_rounding = 0;
                square_target.window_rounding_power = 2;
                require(opening.render_window(
                            openSource, square_target, s::WindowDrawMode::Replay, tick, error),
                    "inset Open square replay: " + error);
                const auto square = readOpen();
                compare(owner, square, tick);
                std::size_t margin_pixels = 0, outside_capture_pixels = 0;
                for (unsigned y = 0; y < insetCanvasHeight; ++y)
                    for (unsigned x = 0; x < insetCanvasWidth; ++x) {
                        const bool inCapture = x >= captureX && x < captureX + insetWidth &&
                                               y >= captureY && y < captureY + insetHeight;
                        const auto p = (std::size_t(y) * insetCanvasWidth + x) * 4;
                        const bool visible = square[p] > 3 || square[p + 1] > 3 ||
                                             square[p + 2] > 3 || square[p + 3] > 3;
                        if (visible && inCapture &&
                            (x < bodyX || x >= bodyX + bodyWidth || y < bodyY ||
                                y >= bodyY + bodyHeight))
                            ++margin_pixels;
                        if (visible && !inCapture) ++outside_capture_pixels;
                    }
                if (expected_open.particles().empty() || margin_pixels == 0 ||
                    outside_capture_pixels == 0)
                    continue;
                saw_capture_margin = true;
                saw_outside_capture = true;
                auto rounded_target = open_target;
                rounded_target.window_rounding = 12;
                rounded_target.window_rounding_power = 2;
                require(opening.render_window(
                            openSource, rounded_target, s::WindowDrawMode::Replay, tick, error),
                    "inset Open rounded replay: " + error);
                const auto rounded = readOpen();
                constexpr float radius = 12.0F, smoothing = 0.58788F;
                for (unsigned y = 0; y < insetCanvasHeight; ++y)
                    for (unsigned x = 0; x < insetCanvasWidth; ++x) {
                        const bool outsideBody = x < bodyX || x >= bodyX + bodyWidth || y < bodyY ||
                                                 y >= bodyY + bodyHeight;
                        bool outside_rounded = outsideBody;
                        if (!outsideBody) {
                            const float px = std::abs((static_cast<float>(x - bodyX) + 0.5F) -
                                                      bodyWidth * 0.5F) -
                                             (bodyWidth * 0.5F - radius) + 1.0F / bodyWidth;
                            const float py = std::abs((static_cast<float>(y - bodyY) + 0.5F) -
                                                      bodyHeight * 0.5F) -
                                             (bodyHeight * 0.5F - radius) + 1.0F / bodyHeight;
                            outside_rounded =
                                px + py > radius && std::hypot(px, py) > radius + smoothing + 0.5F;
                        }
                        if (!outside_rounded) continue;
                        const auto p = (std::size_t(y) * insetCanvasWidth + x) * 4;
                        require(rounded[p] <= 3 && rounded[p + 1] <= 3 && rounded[p + 2] <= 3 &&
                                    rounded[p + 3] <= 3,
                            "rounded Open leaked premultiplied RGBA outside the client body "
                            "silhouette");
                    }
                const auto center = (std::size_t(captureY + insetHeight / 2) * insetCanvasWidth +
                                        captureX + insetWidth / 2) *
                                    4;
                require(square[center + 3] > 3 && rounded[center + 3] > 3,
                    "rounded Open clipped content inside the client body");
                exterior_progress[exterior_samples++] =
                    static_cast<float>(expected_open.front().progress);
            }
            require(saw_capture_margin, "square Open replay did not expose decoration margins");
            require(saw_outside_capture,
                "square Open replay did not expose detached particles outside capture bounds");
            require(exterior_samples == 2 && exterior_progress[1] > exterior_progress[0],
                "rounded Open body silhouette was not checked at two active progress points");
            glDeleteFramebuffers(1, &openFbo);
            glDeleteTextures(1, &openPkg);
            glDeleteTextures(1, &openSrc);
        }
        glDeleteFramebuffers(1, &largePkgFbo);
        glDeleteFramebuffers(1, &largeRefFbo);
        glDeleteTextures(1, &largeSrc);
        glDeleteTextures(1, &largePkg);
        glDeleteTextures(1, &largeRef);
    }
    // A retained close must preserve the actual presented Open solver, including
    // its seed and particles, not just restart an apparently similar front.
    {
        s::Instance retained;
        require(retained.initialize(program, WIDTH, HEIGHT, error), error);
        hyprimate::BurnSimulation expected;
        expected.open(CAPTURE, params, replay_seed);
        for (unsigned tick = 1; tick <= 24; ++tick) {
            auto wire = observation(tick);
            expected.advance(DT, CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(retained.observe_window(wire, native_values, step, error),
                "retained open observe: " + error);
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame const frame{.tick = tick,
                .seed = replay_seed,
                .event = s::Event::Open,
                .elapsed = float(tick * DT),
                .duration = float(DURATION),
                .width = WIDTH,
                .height = HEIGHT,
                .scale = 1};
            require(retained.project_window(wire, frame, error), "retained open project: " + error);
            require(retained.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "retained open render: " + error);
        }
        expected.close(CAPTURE, params, replay_seed + 19);
        for (unsigned tick = 25; tick < 700; ++tick) {
            auto wire = observation(tick);
            wire.event = HYPRIMATE_CLOSE;
            wire.event_seed = replay_seed + 19;
            wire.previous_event = HYPRIMATE_OPEN;
            wire.flags |= HYPRIMATE_WINDOW_DYING;
            if (tick == 25)
                wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            expected.advance(DT, CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(retained.observe_window(wire, native_values, step, error),
                "retained close observe: " + error);
            require(step.status ==
                        (expected.active() ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
                "retained close completion differs");
            if (!expected.active()) break;
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame const frame{.tick = tick,
                .seed = replay_seed + 19,
                .event = s::Event::Close,
                .elapsed = float((tick - 24) * DT),
                .duration = float(DURATION),
                .width = WIDTH,
                .height = HEIGHT,
                .scale = 1};
            require(
                retained.project_window(wire, frame, error), "retained close project: " + error);
            require(retained.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "retained close render: " + error);
            require(material.draw(expected, placement, src, refFbo), "native retained draw");
            compare(pixels(refFbo), pixels(pkgFbo), tick);
        }
        require(!expected.active() && expected.front().progress == 0,
            "retained close did not terminate");
    }
    // Compare a visible veil against the same veil-free close. The consumed-sheet
    // tail is checked above with a crop large enough to guarantee debris coverage.
    {
        s::Instance veiled, clear;
        require(veiled.initialize(program, WIDTH, HEIGHT, error), error);
        require(clear.initialize(program, WIDTH, HEIGHT, error), error);
        auto veil_values = *defaults;
        veil_values[scorchIndex].numbers[0] = .22;
        bool observed = false, terminal = false;
        for (unsigned tick = 1; tick < 700; ++tick) {
            auto wire = observation(tick);
            wire.event = HYPRIMATE_CLOSE;
            wire.flags |= HYPRIMATE_WINDOW_DYING;
            HyprimateWindowStepResultV1 a{}, b{};
            require(veiled.observe_window(wire, veil_values, a, error), "veil observe: " + error);
            require(clear.observe_window(wire, native_values, b, error), "clear observe: " + error);
            require(a.status == b.status, "veil changed lifecycle status");
            if (a.status == HYPRIMATE_WINDOW_COMPLETE) {
                terminal = true;
                break;
            }
            require(a.status == HYPRIMATE_WINDOW_DRAW, "veil close did not draw");
            if (tick != 24 && tick != 48 && tick != 72) continue;
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame const frame{.tick = tick,
                .seed = replay_seed,
                .event = s::Event::Close,
                .elapsed = float(tick * DT),
                .duration = float(DURATION),
                .width = WIDTH,
                .height = HEIGHT,
                .scale = 1};
            require(veiled.project_window(wire, frame, error), "veil project: " + error);
            require(veiled.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "veil render: " + error);
            const auto withVeil = pixels(pkgFbo);
            require(clear.project_window(wire, frame, error), "clear project: " + error);
            require(clear.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "clear render: " + error);
            const auto withoutVeil = pixels(pkgFbo);
            for (std::size_t p = 0; p < withVeil.size(); p += 4)
                observed |= withVeil[p + 3] > withoutVeil[p + 3] + 3;
        }
        require(
            observed && terminal, "configured scorch veil did not add visible pixels or complete");
    }
    visual_continuation_scope(program, pkgFbo, pkg);
    {
        s::Instance visual;
        require(visual.initialize_continuation(program, 1, CANVAS_W, CANVAS_H, error), error);
        s::Target visual_target{pkgFbo, pkg, CANVAS_W, CANVAS_H};
        visual_target.clear_before_render = true;
        HyprimateContinuationScreenV1 screen{1, 0, DT, CANVAS_W, CANVAS_H, {0, 0}};
        const HyprimateContinuationOutputV1 output{{0, 0, 960, 640}, 1, 11, 0, 1};
        HyprimateContinuationFrameResultV1 result{};
        std::array<HyprimateContinuationDrawV1, 1> draws{};
        BurnGroundRecord record{};
        record.event = HYPRIMATE_CLOSE;
        record.flags = HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | HYPRIMATE_WINDOW_DYING;
        record.seed_lo = 71;
        record.seed_hi = 19;
        record.capture[0] = 160;
        record.capture[1] = 90;
        record.capture[2] = 420;
        record.capture[3] = 260;
        record.progress = 0;
        record.sample_s = DT;
        record.elapsed_s = DT;
        record.variation = .7F;
        record.front_width = .055F;
        record.scorch_lifetime = .3F;
        record.healing_duration = .4F;
        const s::ContinuationInput input{71, 0, 11, std::as_bytes(std::span(&record, 1))};
        require(visual.update_continuation(
                    screen, output, std::span(&input, 1), visual_target, result, draws, error),
            "scorch visual update: " + error);
        require(result.status == HYPRIMATE_CONTINUATION_RUNNING && result.draw_count == 1,
            "settled close did not publish scorch");
        require(
            visual.render_continuation(0, visual_target, error), "scorch visual draw: " + error);
        const auto scorch = pixels(pkgFbo);
        bool dark = false;
        for (std::size_t p = 0; p < scorch.size(); p += 4)
            dark |= scorch[p + 3] > 5 && scorch[p] * 2 < scorch[p + 3] &&
                    scorch[p + 1] * 2 < scorch[p + 3] && scorch[p + 2] * 2 < scorch[p + 3];
        require(dark, "settled close did not darken the scene");
        require(visual.accept_continuation(screen.tick), "scorch visual acceptance");
        // Add a second settled close in the same scope, well beyond the first
        // footprint. Both sides must survive the next clock advance.
        record.seed_lo = 72;
        record.capture[0] = 680;
        record.capture[1] = 90;
        record.capture[2] = 220;
        record.capture[3] = 260;
        const s::ContinuationInput distant{72, 0, 11, std::as_bytes(std::span(&record, 1))};
        screen.tick = 2;
        screen.elapsed_s = 2 * DT;
        require(visual.update_continuation(
                    screen, output, std::span(&distant, 1), visual_target, result, draws, error),
            "distant scorch update: " + error);
        require(result.status == HYPRIMATE_CONTINUATION_RUNNING && result.draw_count == 1,
            "distant scorch did not publish a draw");
        require(
            visual.render_continuation(0, visual_target, error), "distant scorch draw: " + error);
        const auto combined = pixels(pkgFbo);
        const auto alphaIn = [](const auto &frame, unsigned left, unsigned right) {
            std::uint64_t sum = 0;
            for (unsigned y = 30; y < 150; ++y)
                for (unsigned x = left; x < right; ++x)
                    sum += frame[((CANVAS_H - 1 - y) * CANVAS_W + x) * 4 + 3];
            return sum;
        };
        require(alphaIn(combined, 70, 220) > 0, "earlier scorch disappeared");
        require(alphaIn(combined, 275, 360) > alphaIn(scorch, 275, 360),
            "distant scorch missing from opposite side");
        require(visual.accept_continuation(screen.tick), "distant scorch acceptance");
        screen.tick = 3;
        screen.elapsed_s = 10;
        require(visual.update_continuation(screen, output, {}, visual_target, result, draws, error),
            "scorch expiry update: " + error);
        require(result.status == HYPRIMATE_CONTINUATION_COMPLETE && result.draw_count == 0,
            "settled scorch did not eventually clear");
        require(visual.accept_continuation(screen.tick), "scorch expiry acceptance");
        // A new contribution after complete expiry must start a fresh footprint.
        screen.tick = 4;
        screen.elapsed_s = 10 + DT;
        record.seed_lo = 73;
        const s::ContinuationInput reburnInput{73, 0, 11, std::as_bytes(std::span(&record, 1))};
        require(
            visual.update_continuation(
                screen, output, std::span(&reburnInput, 1), visual_target, result, draws, error),
            "reburn visual update: " + error);
        require(result.status == HYPRIMATE_CONTINUATION_RUNNING && result.draw_count == 1,
            "reburn did not publish a draw");
        require(
            visual.render_continuation(0, visual_target, error), "reburn visual draw: " + error);
        const auto reburn = pixels(pkgFbo);
        require(alphaIn(reburn, 275, 360) > 0 && alphaIn(reburn, 70, 220) == 0,
            "reburn retained expired scorch or missed its new location");
        require(visual.accept_continuation(screen.tick), "reburn visual acceptance");
        screen.tick = 5;
        screen.elapsed_s = 20;
        require(visual.update_continuation(screen, output, {}, visual_target, result, draws, error),
            "reburn expiry update: " + error);
        require(result.status == HYPRIMATE_CONTINUATION_COMPLETE && result.draw_count == 0,
            "reburn did not eventually clear");
        require(visual.accept_continuation(screen.tick), "reburn expiry acceptance");
    }
    {
        s::Instance disabled;
        require(disabled.initialize(program, WIDTH, HEIGHT, error), error);
        auto wire = observation(1);
        wire.flags &= ~HYPRIMATE_WINDOW_OPEN_ENABLED;
        HyprimateWindowStepResultV1 step{};
        require(disabled.observe_window(wire, *defaults, step, error),
            "disabled open observe: " + error);
        require(step.status == HYPRIMATE_WINDOW_DECLINE, "disabled open did not decline");
        require(step.action == HYPRIMATE_WINDOW_ACTION_NONE, "disabled open drove the body");
    }
    {
        s::Instance uncommitted;
        require(uncommitted.initialize(program, WIDTH, HEIGHT, error), error);
        auto wire = observation(1);
        HyprimateWindowStepResultV1 step{};
        require(uncommitted.observe_window(wire, *defaults, step, error),
            "uncommitted open observe: " + error);
        wire = observation(2);
        wire.event = HYPRIMATE_CLOSE;
        wire.previous_event = HYPRIMATE_OPEN;
        wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY |
                      HYPRIMATE_WINDOW_DYING;
        require(!uncommitted.observe_window(wire, *defaults, step, error),
            "uncommitted retained close accepted");
    }
    {
        s::Instance zero;
        require(zero.initialize(program, WIDTH, HEIGHT, error), error);
        auto wire = observation(1);
        wire.delta_s = 0;
        wire.event_elapsed_s = 0;
        HyprimateWindowStepResultV1 step{};
        require(zero.observe_window(wire, *defaults, step, error), "zero open observe: " + error);
        wire.phase = HYPRIMATE_WINDOW_PROJECT;
        s::Frame const frame{.tick = 1,
            .seed = replay_seed,
            .event = s::Event::Open,
            .duration = float(DURATION),
            .width = WIDTH,
            .height = HEIGHT,
            .scale = 1};
        require(step.status == HYPRIMATE_WINDOW_DRAW, "zero open did not retain ownership");
        const bool projected = zero.project_window(wire, frame, error);
        require(projected, "zero open project: " + error);
        const bool rendered =
            zero.render_window(source, target, s::WindowDrawMode::Owner, 1, error);
        require(rendered, "zero open render: " + error);
        const auto zeroPixels = pixels(pkgFbo);
        require(std::all_of(
                    zeroPixels.begin(), zeroPixels.end(), [](unsigned char c) { return c == 0; }),
            "zero open did not render transparently");
        wire = observation(2);
        wire.event = HYPRIMATE_CLOSE;
        wire.previous_event = HYPRIMATE_OPEN;
        wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY |
                      HYPRIMATE_WINDOW_DYING;
        require(!zero.observe_window(wire, *defaults, step, error),
            "zero-history retained close accepted");
    }
    {
        s::Instance changed;
        require(changed.initialize(program, WIDTH, HEIGHT, error), error);
        auto wire = observation(1);
        wire.event = HYPRIMATE_CLOSE;
        wire.flags |= HYPRIMATE_WINDOW_DYING;
        HyprimateWindowStepResultV1 step{};
        require(
            changed.observe_window(wire, *defaults, step, error), "fixed close observe: " + error);
        wire = observation(2);
        wire.event = HYPRIMATE_CLOSE;
        wire.flags |= HYPRIMATE_WINDOW_DYING;
        wire.capture[0] += 1;
        require(!changed.observe_window(wire, *defaults, step, error), "recentered close accepted");
    }
    {
        s::Instance fractional;
        require(fractional.initialize(program, WIDTH, HEIGHT, error), error);
        auto wire = observation(1);
        wire.event = HYPRIMATE_CLOSE;
        wire.flags |= HYPRIMATE_WINDOW_DYING;
        HyprimateWindowStepResultV1 step{};
        require(fractional.observe_window(wire, *defaults, step, error),
            "initial close observe: " + error);
        wire = observation(2);
        wire.event = HYPRIMATE_CLOSE;
        wire.flags |= HYPRIMATE_WINDOW_DYING;
        wire.scale = 1.5;
        require(!fractional.observe_window(wire, *defaults, step, error),
            "mid-close scale change accepted");
    }
    {
        const GLuint color = texture(1, 1), fbo = framebuffer(color);
        s::Target offscreen{fbo, color, 1, 1};
        offscreen.domain = {float((1000 - CAPTURE.x) / WIDTH),
            float((1000 - CAPTURE.y) / HEIGHT),
            1.F / WIDTH,
            1.F / HEIGHT};
        offscreen.clear_before_render = true;
        offscreen.private_output = s::PrivateOutput{1, 1, 4};
        s::Instance closing;
        require(closing.initialize(program, WIDTH, HEIGHT, error), error);
        hyprimate::BurnSimulation expected;
        expected.close(CAPTURE, params, replay_seed);
        bool projected = false, terminal = false;
        for (unsigned tick = 1; tick < 700; ++tick) {
            auto wire = observation(tick);
            wire.event = HYPRIMATE_CLOSE;
            wire.flags |= HYPRIMATE_WINDOW_DYING;
            put(wire.screen, {1000, 1000, 1280, 960});
            put(wire.work_area, {1000, 1000, 1280, 960});
            expected.advance(DT, CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(closing.observe_window(wire, *defaults, step, error),
                "offscreen observe: " + error);
            require(step.status ==
                        (expected.active() ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
                "offscreen terminal differs");
            if (!expected.active()) {
                terminal = true;
                break;
            }
            if (tick != 1) continue;
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame const frame{.tick = tick,
                .seed = replay_seed,
                .event = s::Event::Close,
                .elapsed = float(DT),
                .duration = float(DURATION),
                .width = WIDTH,
                .height = HEIGHT,
                .scale = 1};
            require(closing.project_window(wire, frame, error), "offscreen project: " + error);
            const auto *pose = closing.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->pose.bounds[0] == 1000 - CAPTURE.x &&
                        pose->pose.bounds[1] == 1000 - CAPTURE.y && pose->pose.bounds[2] == 1 &&
                        pose->pose.bounds[3] == 1,
                "offscreen pose not transparent placeholder");
            require(closing.render_window(source, offscreen, s::WindowDrawMode::Owner, tick, error),
                "offscreen render: " + error);
            std::array<unsigned char, 4> rgba{};
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            require(rgba == std::array<unsigned char, 4>{},
                "offscreen presentation was not transparent");
            projected = true;
        }
        require(projected && terminal, "offscreen close did not finish");
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &color);
    }
    // Native Shape coverage is independent of client alpha and is not rounded twice.
    {
        constexpr unsigned backingW = 128, backingH = 96;
        std::vector<unsigned char> client_pixels(backingW * backingH * 4);
        for (unsigned y = 0; y < backingH; ++y)
            for (unsigned x = 0; x < backingW; ++x) {
                const auto p = (std::size_t(y) * backingW + x) * 4;
                const unsigned a = 48 + (x * 7 + y * 11) % 208;
                client_pixels[p] = (31 + (x * 73) % 192) * a / 255;
                client_pixels[p + 1] = (29 + (y * 113) % 198) * a / 255;
                client_pixels[p + 2] = (51 + (x * 17 + y * 29) % 180) * a / 255;
                client_pixels[p + 3] = a;
            }
        std::vector<unsigned char> shape_pixels(backingW * backingH * 4);
        const GLuint clientTexture = texture(backingW, backingH, client_pixels.data());
        const GLuint shapeTexture = texture(backingW, backingH);
        const GLuint matteTexture = texture(CANVAS_W, CANVAS_H),
                     matteFbo = framebuffer(matteTexture);
        s::Source shape{shapeTexture, backingW, backingH};
        s::WindowMatteTarget const matte{matteFbo, matteTexture, &shape};
        const auto uploadShape = [&](unsigned width, unsigned height, bool empty = false) {
            std::fill(shape_pixels.begin(), shape_pixels.end(), 0);
            bool fractional = false;
            for (unsigned y = 0; y < backingH; ++y)
                for (unsigned x = 0; x < backingW; ++x) {
                    const auto p = (std::size_t(y) * backingW + x) * 4;
                    shape_pixels[p + 3] = 255;
                    if (empty || x >= width || y >= height) continue;
                    const double qx = std::abs(x + .5 - width * .5) - (width * .5 - 10);
                    const double qy = std::abs(y + .5 - height * .5) - (height * .5 - 10);
                    const double distance = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) +
                                            std::min(std::max(qx, qy), 0.0) - 10;
                    const auto r = static_cast<unsigned char>(
                        std::lround(std::clamp(.5 - distance, 0.0, 1.0) * 255));
                    shape_pixels[p] = shape_pixels[p + 1] = shape_pixels[p + 2] = r;
                    fractional |= r > 0 && r < 255;
                }
            require(empty || fractional, "rounded Shape fixture lacks fractional coverage");
            glBindTexture(GL_TEXTURE_2D, shapeTexture);
            glTexSubImage2D(GL_TEXTURE_2D,
                0,
                0,
                0,
                backingW,
                backingH,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                shape_pixels.data());
            shape.uv = {0, 0, float(width) / backingW, float(height) / backingH};
        };
        const auto targetFor = [&](unsigned width, unsigned height) {
            auto result = target;
            result.domain = {
                -144.F / width, -96.F / height, float(CANVAS_W) / width, float(CANVAS_H) / height};
            return result;
        };
        const auto project = [&](s::Instance &subject,
                                 HyprimateWindowObservationV1 &wire,
                                 unsigned width,
                                 unsigned height) {
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame frame{.tick = wire.tick,
                .seed = replay_seed,
                .event = static_cast<s::Event>(wire.event),
                .elapsed = float(wire.event_elapsed_s),
                .duration = float(DURATION),
                .scale = 1};
            frame.width = width;
            frame.height = height;
            require(subject.project_window(wire, frame, error), "mapped project: " + error);
        };
        const auto checkIdentityMatte = [&](unsigned width, unsigned height) {
            const auto mask = pixels(matteFbo);
            for (unsigned y = 0; y < CANVAS_H; ++y)
                for (unsigned x = 0; x < CANVAS_W; ++x) {
                    const int expected =
                        x >= 144 && x < 144 + width && y >= 96 && y < 96 + height
                            ? shape_pixels[(std::size_t(y - 96) * backingW + x - 144) * 4]
                            : 0;
                    const auto p = (std::size_t(y) * CANVAS_W + x) * 4;
                    for (unsigned c = 0; c < 4; ++c)
                        require(std::abs(int(mask[p + c]) - expected) <= 2,
                            "idle matte changed native Shape coverage");
                }
        };
        for (const auto event : {HYPRIMATE_MOVE, HYPRIMATE_RESIZE}) {
            const unsigned width = WIDTH + (event == HYPRIMATE_RESIZE ? 8 : 0);
            const unsigned height = HEIGHT + (event == HYPRIMATE_RESIZE ? 6 : 0);
            // Pure horizontal drag and bottom-right expansion (no wallpaper revealed).
            const Box capture{CAPTURE.x + (event == HYPRIMATE_MOVE ? 12 : 0),
                CAPTURE.y,
                double(width),
                double(height)};
            for (const bool transparent : {false, true}) {
                auto input = client_pixels;
                if (transparent) std::fill(input.begin(), input.end(), 0);
                glBindTexture(GL_TEXTURE_2D, clientTexture);
                glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    0,
                    0,
                    backingW,
                    backingH,
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    input.data());
                uploadShape(width, height);
                s::Source const client{clientTexture, backingW, backingH, shape.uv};
                auto destination = targetFor(width, height);
                s::Instance motion;
                require(motion.initialize(program, width, height, error), error);
                auto wire = observation(1);
                wire.event = event;
                wire.flags |= HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
                wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE |
                                    (event == HYPRIMATE_MOVE ? HYPRIMATE_WINDOW_TRANSLATED
                                                             : HYPRIMATE_WINDOW_RESIZED);
                put(wire.body, capture);
                put(wire.capture, capture);
                put(wire.goal_body, capture);
                put(wire.rest_capture, capture);
                put(wire.motion_from_body, CAPTURE);
                put(wire.motion_from_capture, CAPTURE);
                put(wire.motion_body, capture);
                put(wire.motion_capture, capture);
                wire.sample_s = DT;
                HyprimateWindowStepResultV1 step{};
                require(motion.observe_window(wire, *defaults, step, error),
                    "motion observe: " + error);
                require(step.status == HYPRIMATE_WINDOW_DRAW, "motion must draw client");
                project(motion, wire, width, height);
                require(motion.render_window_pair(
                            client, destination, s::WindowDrawMode::Owner, 1, &matte, error),
                    "idle pair: " + error);
                const auto checkMotion = [&](bool active) {
                    const auto color = pixels(pkgFbo);
                    unsigned hot_contact = 0;
                    for (unsigned y = 0; y < height; ++y)
                        for (unsigned x = 0; x < width; ++x) {
                            const auto p = (std::size_t(y + 96) * CANVAS_W + x + 144) * 4;
                            const auto q = (std::size_t(y) * backingW + x) * 4;
                            const bool movingEdge = event == HYPRIMATE_MOVE
                                                        ? x < 14
                                                        : x + 14 >= width || y + 14 >= height;
                            for (unsigned c = 0; c < 4; ++c)
                                if (c == 3 || !active || transparent || !movingEdge)
                                    require(std::abs(int(color[p + c]) - int(input[q + c])) <= 3,
                                        "motion changed coverage, stationary edge or client "
                                        "interior");
                            if ((event == HYPRIMATE_MOVE ? x == 0 : x + 1 == width) &&
                                color[p] > color[p + 2] + 32)
                                ++hot_contact;
                        }
                    if (active && !transparent)
                        require(hot_contact > height / 2, "moving edge did not glow");
                };
                checkMotion(true);
                checkIdentityMatte(width, height);
                destination.window_rounding = 11;
                require(motion.render_window_pair(
                            client, destination, s::WindowDrawMode::Replay, 1, &matte, error),
                    "rounded pair replay: " + error);
                checkIdentityMatte(width, height);
                uploadShape(width, height, true);
                require(motion.render_window_pair(
                            client, destination, s::WindowDrawMode::Replay, 1, &matte, error),
                    "red-zero pair: " + error);
                const auto zero = pixels(matteFbo);
                require(std::all_of(zero.begin(), zero.end(), [](auto c) { return c == 0; }),
                    "red-zero/alpha-one Shape produced matte");
                wire.phase = HYPRIMATE_WINDOW_OBSERVE;
                wire.delta_s = DT;
                wire.flags &= ~HYPRIMATE_WINDOW_EVENT_ENTRY;
                wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE;
                put(wire.motion_from_body, capture);
                put(wire.motion_from_capture, capture);
                for (unsigned i = 0; i < 14; ++i) {
                    ++wire.tick;
                    wire.event_elapsed_s += DT;
                    require(motion.observe_window(wire, *defaults, step, error), error);
                }
                project(motion, wire, width, height);
                destination.window_rounding = 0;
                uploadShape(width, height);
                require(
                    motion.render_window_pair(
                        client, destination, s::WindowDrawMode::Owner, wire.tick, &matte, error),
                    error);
                checkMotion(false);
                checkIdentityMatte(width, height);
                wire.phase = HYPRIMATE_WINDOW_OBSERVE;
                wire.delta_s = DT;
                ++wire.tick;
                wire.motion_flags |= HYPRIMATE_WINDOW_WORKSPACE_SHIFTED;
                require(motion.observe_window(wire, *defaults, step, error),
                    "shifted motion observe: " + error);
                require(
                    step.status == HYPRIMATE_WINDOW_DECLINE, "workspace displacement must decline");
            }
        }
        glBindTexture(GL_TEXTURE_2D, clientTexture);
        glTexSubImage2D(GL_TEXTURE_2D,
            0,
            0,
            0,
            backingW,
            backingH,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            client_pixels.data());
        s::Instance moving;
        require(moving.initialize(program, WIDTH, HEIGHT, error), error);
        hyprimate::BurnSimulation moving_native;
        moving_native.open(CAPTURE, params, replay_seed);
        Box previous = CAPTURE;
        for (unsigned tick = 1; tick <= 36; ++tick) {
            const auto event = tick <= 12   ? HYPRIMATE_OPEN
                               : tick <= 24 ? HYPRIMATE_MOVE
                                            : HYPRIMATE_RESIZE;
            Box capture = CAPTURE;
            if (tick > 12) {
                capture.x += std::min(tick - 12, 12U);
                capture.y += 2 * std::min(tick - 12, 12U);
            }
            if (tick > 24) {
                capture.w += tick - 24;
                capture.h += (tick - 24) / 2;
            }
            const auto width = static_cast<unsigned>(capture.w),
                       height = static_cast<unsigned>(capture.h);
            auto wire = observation(tick);
            wire.event = event;
            put(wire.body, capture);
            put(wire.capture, capture);
            put(wire.goal_body, capture);
            put(wire.rest_capture, capture);
            if (event != HYPRIMATE_OPEN) {
                wire.flags |= HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
                wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE |
                                    (event == HYPRIMATE_MOVE ? HYPRIMATE_WINDOW_TRANSLATED
                                                             : HYPRIMATE_WINDOW_RESIZED);
                wire.previous_event = event == HYPRIMATE_MOVE ? HYPRIMATE_OPEN : HYPRIMATE_MOVE;
                wire.event_elapsed_s = (tick - (event == HYPRIMATE_MOVE ? 12 : 24)) * DT;
                if (tick == 13 || tick == 25)
                    wire.flags |=
                        HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
                put(wire.motion_from_body, previous);
                put(wire.motion_from_capture, previous);
                put(wire.motion_body, capture);
                put(wire.motion_capture, capture);
                wire.sample_s = DT;
            }
            moving_native.advance(DT, capture);
            HyprimateWindowStepResultV1 step{};
            require(moving.observe_window(wire, native_values, step, error),
                "retained motion observe: " + error);
            require(step.status == HYPRIMATE_WINDOW_DRAW,
                "active Open material was lost during motion");
            project(moving, wire, width, height);
            const auto *pose = moving.window_pose(s::WindowPoseSelection::Staged);
            require(pose, "missing retained motion pose");
            auto bounds = moving_native.bounds();
            bounds.x -= capture.x;
            bounds.y -= capture.y;
            const std::array expected{bounds.x, bounds.y, bounds.w, bounds.h};
            for (unsigned i = 0; i < 4; ++i)
                require(std::abs(pose->pose.bounds[i] - expected[i]) < .002,
                    "retained material bounds differ");
            uploadShape(width, height);
            s::Source const client{clientTexture, backingW, backingH, shape.uv};
            auto const destination = targetFor(width, height);
            require(moving.render_window_pair(
                        client, destination, s::WindowDrawMode::Owner, tick, &matte, error),
                "retained motion pair: " + error);
            auto native_placement = placement;
            native_placement.source.w = width;
            native_placement.source.h = height;
            native_placement.texture_size = {backingW, backingH};
            require(material.draw(moving_native, native_placement, clientTexture, refFbo),
                "native retained material draw");
            compare(pixels(refFbo), pixels(pkgFbo), tick);
            previous = capture;
        }
        // A visible source-free opening rim must never become blur coverage.
        {
            std::vector<unsigned char> transparent(client_pixels.size(), 0);
            glBindTexture(GL_TEXTURE_2D, clientTexture);
            glTexSubImage2D(GL_TEXTURE_2D,
                0,
                0,
                0,
                backingW,
                backingH,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                transparent.data());
            uploadShape(WIDTH, HEIGHT, true);
            s::Source const client{clientTexture, backingW, backingH, shape.uv};
            auto const destination = targetFor(WIDTH, HEIGHT);
            s::Instance rim;
            require(rim.initialize(program, WIDTH, HEIGHT, error), error);
            auto wire = observation(1);
            wire.delta_s = DURATION * .4;
            wire.event_elapsed_s = wire.delta_s;
            HyprimateWindowStepResultV1 step{};
            auto blue = rim_values;
            blue[parameterIndex("fire_color")].numbers = {0.F, .53F, 1.F, 1.F};
            require(rim.observe_window(wire, blue, step, error), "rim observe: " + error);
            project(rim, wire, WIDTH, HEIGHT);
            require(rim.render_window_pair(
                        client, destination, s::WindowDrawMode::Owner, 1, &matte, error),
                "rim pair: " + error);
            const auto color = pixels(pkgFbo), mask = pixels(matteFbo);
            std::size_t blue_rim = 0;
            for (std::size_t i = 0; i < color.size(); i += 4)
                blue_rim += color[i + 2] > color[i] + 32 && color[i + 1] > color[i];
            require(blue_rim > 0, "custom blue opening rim was not visible");
            require(std::all_of(mask.begin(), mask.end(), [](auto c) { return c == 0; }),
                "source-free opening emission leaked into matte");
        }
        glDeleteFramebuffers(1, &matteFbo);
        glDeleteTextures(1, &matteTexture);
        glDeleteTextures(1, &shapeTexture);
        glDeleteTextures(1, &clientTexture);
    }
    require(close_compared > 0, "no close frames compared");
    material.release();
    glDeleteProgram(nativeProgram);
    glDeleteFramebuffers(1, &pkgFbo);
    glDeleteFramebuffers(1, &refFbo);
    glDeleteTextures(1, &src);
    glDeleteTextures(1, &pkg);
    glDeleteTextures(1, &ref);
    std::printf("Burn Open: %u frames; handoff tick %u; Close: %u frames\n",
        compared,
        complete,
        close_compared);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Burn replay: %s\n", e.what());
    return 1;
}

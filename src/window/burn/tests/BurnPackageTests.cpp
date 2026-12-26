#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "../../../../effects/burn/ground_record.hpp"
#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/burn/BurnDynamics.hpp"

namespace {
    namespace s = hyprimate::shader;
    using hyprimate::Box;

    constexpr unsigned WIDTH = 96, HEIGHT = 64, CANVAS_W = 256, CANVAS_H = 192;
    constexpr unsigned WIN_X = 80, WIN_Y = 64;
    constexpr Box CAPTURE{200, 180, WIDTH, HEIGHT};
    constexpr std::uint64_t SEED = 0x879a43d6f219b012ULL;
    constexpr double DT = 1.0 / 64.0, DURATION = 1.5;

    bool g_update_golden = false;
    bool g_software_renderer = false;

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
        o.acquisition_seed = SEED + 1;
        o.event_seed = SEED;
        o.event = HyprimateOpen;
        o.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        o.phase = HyprimateWindowObserve;
        o.flags = HyprimateWindowOpenEnabled | HyprimateWindowWorkspaceVisible;
        if (tick == 1) o.flags |= HyprimateWindowEventEntry;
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

    s::Frame make_frame(
        unsigned tick, s::Event event, float w = WIDTH, float h = HEIGHT, float scale = 1.F) {
        s::Frame frame{};
        frame.tick = tick;
        frame.seed = SEED;
        frame.event = event;
        frame.elapsed = float(tick * DT);
        frame.duration = float(DURATION);
        frame.width = w;
        frame.height = h;
        frame.scale = scale;
        return frame;
    }

    GLuint make_texture(unsigned w, unsigned h, const void *data = nullptr) {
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

    GLuint make_framebuffer(GLuint color) {
        GLuint f = 0;
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "incomplete burn framebuffer");
        return f;
    }

    std::vector<unsigned char> read_pixels(
        GLuint fbo, unsigned w = CANVAS_W, unsigned h = CANVAS_H) {
        std::vector<unsigned char> data(std::size_t(w) * h * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
        return data;
    }

    std::size_t count_visible(const std::vector<unsigned char> &pixels) {
        std::size_t visible = 0;
        for (std::size_t i = 3; i < pixels.size(); i += 4) visible += pixels[i] != 0;
        return visible;
    }

    std::size_t count_changed(
        const std::vector<unsigned char> &a, const std::vector<unsigned char> &b) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < a.size(); i += 4) {
            count += std::max({std::abs(int(a[i]) - int(b[i])),
                         std::abs(int(a[i + 1]) - int(b[i + 1])),
                         std::abs(int(a[i + 2]) - int(b[i + 2])),
                         std::abs(int(a[i + 3]) - int(b[i + 3]))}) > 3;
        }
        return count;
    }

    golden_image::Tolerance golden_tolerance() {
        if (g_software_renderer) {
            return {.max_delta = 1,
                .mean_delta = 0.01,
                .outlier_threshold = 1,
                .max_outliers = 0,
                .exact_alpha = true};
        }
        // Calibrated against NVIDIA RTX 2070 SUPER GLES 3.2 vs Mesa llvmpipe GLES 3.0
        // (measured: mean=0.0010..0.0086, max=1..50, outliers(>8)=0..11 / 49152 px).
        return {.max_delta = 64,
            .mean_delta = 0.05,
            .outlier_threshold = 8,
            .max_outliers = 48,
            .exact_alpha = false};
    }

    void verify_golden(const std::string &name,
        const std::vector<unsigned char> &pixels,
        unsigned w = CANVAS_W,
        unsigned h = CANVAS_H) {
        const auto path = std::filesystem::path(BURN_GOLDEN_DIR) / (name + ".png");
        require(golden_image::verify_or_update(
                    path, w, h, pixels.data(), golden_tolerance(), g_update_golden, name.c_str()),
            "golden mismatch: " + name);
    }

    std::size_t param_index(const s::Program &program, std::string_view name) {
        const auto &params = program.package().parameters;
        const auto it = std::find_if(
            params.begin(), params.end(), [&](const auto &p) { return p.name == name; });
        require(it != params.end(), "missing parameter: " + std::string(name));
        return static_cast<std::size_t>(it - params.begin());
    }

    s::Target make_target(GLuint fbo,
        GLuint tex,
        float ox = float(WIN_X),
        float oy = float(WIN_Y),
        float w = float(WIDTH),
        float h = float(HEIGHT)) {
        s::Target target{fbo, tex, CANVAS_W, CANVAS_H};
        target.domain = {-ox / w, -oy / h, float(CANVAS_W) / w, float(CANVAS_H) / h};
        target.clear_before_render = true;
        target.private_output = s::PrivateOutput{CANVAS_W, CANVAS_H, CANVAS_W * CANVAS_H * 4};
        return target;
    }

    void check_open_and_rounding(s::Program &program,
        const std::vector<s::Value> &defaults,
        GLuint src,
        const std::vector<unsigned char> &src_image,
        GLuint pkg_fbo,
        GLuint pkg_tex) {
        const auto fire_color_idx = param_index(program, "fire_color");
        const auto opening_rim_idx = param_index(program, "opening_rim");
        auto no_rim_values = defaults;
        no_rim_values[opening_rim_idx].numbers[0] = 0.F;
        auto blue_values = defaults;
        blue_values[fire_color_idx].numbers = {0.F, .53F, 1.F, 1.F};

        std::string error;
        s::Instance instance;
        s::Instance no_rim;
        s::Instance blue_inst;
        require(instance.initialize(program, WIDTH, HEIGHT, error), error);
        require(no_rim.initialize(program, WIDTH, HEIGHT, error), error);
        require(blue_inst.initialize(program, WIDTH, HEIGHT, error), error);
        instance.profile_wasm(true);

        const s::Source source{src, WIDTH, HEIGHT};
        const auto target = make_target(pkg_fbo, pkg_tex);

        hyprimate::BurnParams params;
        params.duration = DURATION;
        params.curl = .8F;
        params.ember_density = .65F;
        params.fragment_density = .55F;
        params.variation = .7F;
        hyprimate::BurnSimulation native;
        native.open(CAPTURE, params, SEED);

        bool saw_golden = false, saw_rim = false, checked_rounding = false, replayed = false;
        unsigned completed_tick = 0;
        std::vector<unsigned char> settled_frame;

        for (unsigned tick = 1; tick < 300; ++tick) {
            auto wire = observation(tick);
            native.advance(DT, CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(instance.observe_window(wire, defaults, step, error),
                "open observe tick " + std::to_string(tick) + ": " + error);
            HyprimateWindowStepResultV1 no_rim_step{};
            require(no_rim.observe_window(wire, no_rim_values, no_rim_step, error),
                "no-rim observe: " + error);
            HyprimateWindowStepResultV1 blue_step{};
            require(blue_inst.observe_window(wire, blue_values, blue_step, error),
                "blue observe: " + error);
            require(
                step.status == (native.active() ? HyprimateWindowDraw : HyprimateWindowComplete),
                "open handoff tick differs");
            require(step.action == (tick == 1 ? HyprimateWindowDrive : HyprimateWindowActionNone),
                "open body action differs");
            require(no_rim_step.status == step.status && blue_step.status == step.status,
                "opening rim or fire_color perturbed lifecycle");
            if (!native.active()) {
                completed_tick = tick;
                break;
            }

            wire.phase = HyprimateWindowProject;
            wire.delta_s = 0;
            const auto frame = make_frame(tick, s::Event::Open);
            require(instance.project_window(wire, frame, error), "open project: " + error);
            const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->tick == tick, "open staged pose missing");
            auto bounds = native.bounds();
            bounds.x -= CAPTURE.x;
            bounds.y -= CAPTURE.y;
            const std::array expected_bounds{bounds.x, bounds.y, bounds.w, bounds.h};
            for (unsigned i = 0; i < 4; ++i) {
                require(std::abs(pose->pose.bounds[i] - expected_bounds[i]) < .002,
                    "open bounds mismatch");
            }

            if (tick == 1) {
                require(
                    !instance.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
                    "uncommitted burn open replay admitted");
            }

            const bool near_settled = native.front().progress >= 0.999;
            if (tick == 36 || near_settled || (!checked_rounding && tick >= 55)) {
                require(
                    instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "open owner render: " + error);
                const auto actual = read_pixels(pkg_fbo);
                if (tick == 36) {
                    require(count_visible(actual) > 500, "burn open mid frame empty");
                    verify_golden("open-mid-rim", actual);
                    saw_golden = true;

                    // Committed replay must be byte-identical with zero uploads and zero WASM
                    // calls.
                    const auto uploads = instance.statistics().upload_bytes;
                    const auto calls = instance.wasm_statistics().host_calls;
                    require(instance.render_window(
                                source, target, s::WindowDrawMode::Replay, tick, error),
                        "open committed replay: " + error);
                    require(instance.statistics().upload_bytes == uploads &&
                                instance.wasm_statistics().host_calls == calls,
                        "open replay mutated guest or uploaded data");
                    require(read_pixels(pkg_fbo) == actual, "open replay pixels drifted");
                    require(!instance.render_window(
                                source, target, s::WindowDrawMode::Replay, tick + 1, error),
                        "wrong-tick open replay admitted");
                    replayed = true;

                    // Compare default warm rim vs no-rim and custom blue fire_color.
                    require(no_rim.project_window(wire, frame, error), "no-rim project: " + error);
                    require(
                        no_rim.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                        "no-rim render: " + error);
                    const auto plain = read_pixels(pkg_fbo);
                    for (unsigned y = WIN_Y; y < WIN_Y + HEIGHT; ++y) {
                        for (unsigned x = WIN_X; x < WIN_X + WIDTH; ++x) {
                            const auto p = (std::size_t(y) * CANVAS_W + x) * 4;
                            saw_rim |= plain[p + 3] == 0 && actual[p + 3] > 3 &&
                                       actual[p] > actual[p + 1] + 2 &&
                                       actual[p + 1] > actual[p + 2] + 1;
                        }
                    }

                    require(blue_inst.project_window(wire, frame, error), "blue project: " + error);
                    require(blue_inst.render_window(
                                source, target, s::WindowDrawMode::Owner, tick, error),
                        "blue render: " + error);
                    const auto blue_frame = read_pixels(pkg_fbo);
                    require(count_changed(actual, blue_frame) > 50,
                        "custom blue fire_color did not visibly change opening frame");
                    verify_golden("open-mid-blue", blue_frame);
                }
                if (near_settled) {
                    settled_frame = actual;
                }
                if (!checked_rounding && tick >= 55) {
                    auto render_rounded = [&](float radius, float power) {
                        auto cand = target;
                        cand.window_rounding = radius;
                        cand.window_rounding_power = power;
                        require(instance.render_window(
                                    source, cand, s::WindowDrawMode::Replay, tick, error),
                            "rounded replay: " + error);
                        return read_pixels(pkg_fbo);
                    };
                    const auto square = render_rounded(0.F, 2.F);
                    const auto circle = render_rounded(12.F, 2.F);
                    const auto superellipse = render_rounded(12.F, 4.F);
                    const auto alpha_at =
                        [&](const std::vector<unsigned char> &img, unsigned x, unsigned y) {
                            return img[(std::size_t(WIN_Y + y) * CANVAS_W + WIN_X + x) * 4 + 3];
                        };
                    const std::array<std::array<unsigned, 2>, 4> corners{
                        {{2, 2}, {WIDTH - 3, 2}, {2, HEIGHT - 3}, {WIDTH - 3, HEIGHT - 3}}};
                    unsigned hits = 0;
                    for (const auto &[cx, cy] : corners) {
                        if (alpha_at(square, cx, cy) <= 16) continue;
                        require(alpha_at(circle, cx, cy) + 4 < alpha_at(square, cx, cy),
                            "circular rounding did not trim visible corner");
                        require(alpha_at(superellipse, cx, cy) > alpha_at(circle, cx, cy) + 8,
                            "superellipse rounding exponent did not change corner coverage");
                        ++hits;
                    }
                    if (hits > 0) {
                        const auto center =
                            (std::size_t(WIN_Y + HEIGHT / 2) * CANVAS_W + WIN_X + WIDTH / 2) * 4;
                        for (unsigned c = 0; c < 4; ++c) {
                            require(
                                std::abs(int(square[center + c]) - int(circle[center + c])) <= 3,
                                "rounding altered central source content");
                        }
                        checked_rounding = true;
                    }
                }
            }
        }
        require(completed_tick > 90 && saw_golden && saw_rim && replayed && checked_rounding,
            "burn open missed completion, golden, rim, replay, or rounding");

        // Settled frame near end of Open must converge to the exact source (allowing only
        // sparse fading debris particles over < 5% of the window interior).
        require(native.front().progress == 1.0 && native.particles().empty(),
            "native burn open handoff not settled");
        require(!settled_frame.empty(), "missing settled open frame");
        std::size_t matched = 0, total_interior = 0;
        for (unsigned y = 8; y < HEIGHT - 8; ++y) {
            for (unsigned x = 8; x < WIDTH - 8; ++x) {
                ++total_interior;
                const auto p = (std::size_t(WIN_Y + y) * CANVAS_W + WIN_X + x) * 4;
                const auto q = (std::size_t(y) * WIDTH + x) * 4;
                bool ok = true;
                for (unsigned c = 0; c < 4; ++c) {
                    ok &= std::abs(int(settled_frame[p + c]) - int(src_image[q + c])) <= 2;
                }
                matched += ok;
            }
        }
        require(matched * 100 >= total_interior * 95,
            "settled burn open frame did not converge to exact source");

        // Source-free opening rim must never leak into the blur matte.
        {
            std::vector<unsigned char> empty(WIDTH * HEIGHT * 4, 0);
            const GLuint empty_client = make_texture(WIDTH, HEIGHT, empty.data());
            std::vector<unsigned char> empty_shape(WIDTH * HEIGHT * 4, 0);
            for (std::size_t i = 3; i < empty_shape.size(); i += 4) empty_shape[i] = 255;
            const GLuint shape_tex = make_texture(WIDTH, HEIGHT, empty_shape.data());
            const GLuint matte_tex = make_texture(CANVAS_W, CANVAS_H);
            const GLuint matte_fbo = make_framebuffer(matte_tex);
            s::Source shape_src{shape_tex, WIDTH, HEIGHT};
            s::WindowMatteTarget const matte{matte_fbo, matte_tex, &shape_src};
            s::Source transparent_client{empty_client, WIDTH, HEIGHT};

            auto rim_only = blue_values;
            rim_only[param_index(program, "ember_density")].numbers[0] = 0.F;
            rim_only[param_index(program, "fragment_density")].numbers[0] = 0.F;
            s::Instance rim;
            require(rim.initialize(program, WIDTH, HEIGHT, error), error);
            auto wire = observation(1);
            wire.delta_s = DURATION * .4;
            wire.event_elapsed_s = wire.delta_s;
            HyprimateWindowStepResultV1 step{};
            require(rim.observe_window(wire, rim_only, step, error), "rim-only observe: " + error);
            wire.phase = HyprimateWindowProject;
            wire.delta_s = 0;
            require(rim.project_window(wire, make_frame(1, s::Event::Open), error),
                "rim-only project: " + error);
            require(rim.render_window_pair(
                        transparent_client, target, s::WindowDrawMode::Owner, 1, &matte, error),
                "rim-only pair: " + error);
            const auto color = read_pixels(pkg_fbo);
            const auto mask = read_pixels(matte_fbo);
            std::size_t blue_rim_px = 0;
            for (std::size_t i = 0; i < color.size(); i += 4)
                blue_rim_px += color[i + 2] > color[i] + 32 && color[i + 1] > color[i];
            require(blue_rim_px > 0, "source-free blue opening rim not visible");
            require(std::all_of(mask.begin(), mask.end(), [](auto c) { return c == 0; }),
                "source-free opening rim leaked into blur matte");
            glDeleteFramebuffers(1, &matte_fbo);
            glDeleteTextures(1, &matte_tex);
            glDeleteTextures(1, &shape_tex);
            glDeleteTextures(1, &empty_client);
        }
    }

    std::vector<unsigned char> run_close_variant(s::Program &program,
        const std::vector<s::Value> &defaults,
        GLuint src,
        GLuint pkg_fbo,
        GLuint pkg_tex,
        bool consume,
        int direction,
        const std::string &golden_name,
        unsigned win_w = WIDTH,
        unsigned win_h = HEIGHT,
        unsigned sample_tick = 44,
        bool dense_debris = false) {
        auto values = defaults;
        values[param_index(program, "consume")].integer = consume ? 1 : 0;
        values[param_index(program, "debris_direction")].integer = direction;
        if (dense_debris) {
            values[param_index(program, "ember_density")].numbers[0] = 1.F;
            values[param_index(program, "fragment_density")].numbers[0] = 1.F;
        }

        const Box cap{200, 180, double(win_w), double(win_h)};
        hyprimate::BurnParams params;
        params.duration = DURATION;
        params.curl = .8F;
        params.ember_density = dense_debris ? 1.F : .65F;
        params.fragment_density = dense_debris ? 1.F : .55F;
        params.variation = .7F;
        params.consume = consume;
        params.direction = static_cast<hyprimate::BurnDirection>(direction);
        hyprimate::BurnSimulation expected;
        expected.close(cap, params, SEED);

        std::string error;
        s::Instance closing;
        require(closing.initialize(program, win_w, win_h, error), error);
        const s::Source source{src, win_w, win_h};
        const float ox = float(CANVAS_W - win_w) * 0.5F;
        const float oy = float(CANVAS_H - win_h) * 0.5F;
        const auto target = make_target(pkg_fbo, pkg_tex, ox, oy, float(win_w), float(win_h));

        bool saw_golden = false;
        unsigned terminal = 0;
        std::vector<unsigned char> mid_pixels;

        for (unsigned tick = 1; tick < 700; ++tick) {
            auto wire = observation(tick);
            wire.event = HyprimateClose;
            wire.flags |= HyprimateWindowDying;
            put(wire.body, cap);
            put(wire.capture, cap);
            put(wire.goal_body, cap);
            put(wire.rest_capture, cap);
            expected.advance(DT, cap);
            HyprimateWindowStepResultV1 step{};
            require(closing.observe_window(wire, values, step, error), "close observe: " + error);
            require(
                step.status == (expected.active() ? HyprimateWindowDraw : HyprimateWindowComplete),
                "close lifecycle mismatch");
            require(step.action == HyprimateWindowActionNone, "close unexpectedly drove body");
            if (!expected.active()) {
                terminal = tick;
                break;
            }
            if (tick == sample_tick) {
                wire.phase = HyprimateWindowProject;
                wire.delta_s = 0;
                require(
                    closing.project_window(
                        wire, make_frame(tick, s::Event::Close, float(win_w), float(win_h)), error),
                    "close project: " + error);
                const auto *pose = closing.window_pose(s::WindowPoseSelection::Staged);
                require(pose && pose->tick == tick, "close staged pose missing");
                auto b = expected.bounds();
                b.x = std::max(b.x, 0.0);
                b.y = std::max(b.y, 0.0);
                b.w = std::max(0.0, std::min(b.x + b.w, 1280.0) - b.x);
                b.h = std::max(0.0, std::min(b.y + b.h, 960.0) - b.y);
                const std::array exp_b{b.x - cap.x, b.y - cap.y, b.w, b.h};
                for (unsigned i = 0; i < 4; ++i) {
                    require(
                        std::abs(pose->pose.bounds[i] - exp_b[i]) < .002, "close bounds mismatch");
                }
                require(
                    closing.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "close render: " + error);
                mid_pixels = read_pixels(pkg_fbo);
                require(count_visible(mid_pixels) > 300, "burn close mid frame empty");
                if (!golden_name.empty()) verify_golden(golden_name, mid_pixels);
                saw_golden = true;
            }
        }
        require(
            saw_golden && terminal > sample_tick, "burn close variant did not draw and complete");
        return mid_pixels;
    }

    void check_scaled_close_and_alignment(s::Program &program,
        const std::vector<s::Value> &defaults,
        const std::vector<unsigned char> &base_image,
        GLuint pkg_fbo,
        GLuint pkg_tex) {
        std::string error;
        // Non-device-aligned scale 1.5 capture must be rejected.
        {
            s::Instance bad;
            require(bad.initialize(program, WIDTH, HEIGHT, error), error);
            auto invalid = observation(1);
            invalid.scale = 1.5;
            invalid.capture[0] += .25;
            invalid.rest_capture[0] += .25;
            HyprimateWindowStepResultV1 rejected{};
            require(!bad.observe_window(invalid, defaults, rejected, error),
                "nonaligned 1.5x capture admitted");
        }
        // Device-aligned 1.5x Close capture + isolated snapshot replay.
        constexpr unsigned pw = 144, ph = 96;
        const Box scaledCapture{200.0 + 2.0 / 3.0, 180.0 + 2.0 / 3.0, WIDTH, HEIGHT};
        std::vector<unsigned char> scaled_pixels(pw * ph * 4);
        for (unsigned y = 0; y < ph; ++y) {
            for (unsigned x = 0; x < pw; ++x) {
                std::copy_n(base_image.data() + ((y % HEIGHT) * WIDTH + x % WIDTH) * 4,
                    4,
                    scaled_pixels.data() + (y * pw + x) * 4);
            }
        }
        const GLuint scaled_tex = make_texture(pw, ph, scaled_pixels.data());
        s::Instance scaled;
        require(scaled.initialize(program, pw, ph, error), error);
        const s::Source scaled_src{scaled_tex, pw, ph};
        const auto scaled_target = make_target(pkg_fbo, pkg_tex, 56.F, 48.F, float(pw), float(ph));
        bool saw_golden = false;
        for (unsigned tick = 1; tick <= 48; ++tick) {
            auto wire = observation(tick);
            wire.scale = 1.5;
            wire.event = HyprimateClose;
            wire.flags |= HyprimateWindowDying;
            put(wire.body, scaledCapture);
            put(wire.capture, scaledCapture);
            put(wire.goal_body, scaledCapture);
            put(wire.rest_capture, scaledCapture);
            HyprimateWindowStepResultV1 step{};
            require(scaled.observe_window(wire, defaults, step, error),
                "scaled close observe: " + error);
            require(step.status == HyprimateWindowDraw, "scaled close ended early");
            if (tick == 44) {
                wire.phase = HyprimateWindowProject;
                wire.delta_s = 0;
                require(scaled.project_window(
                            wire, make_frame(tick, s::Event::Close, WIDTH, HEIGHT, 1.5F), error),
                    "scaled close project: " + error);
                require(scaled.render_window(
                            scaled_src, scaled_target, s::WindowDrawMode::Owner, tick, error),
                    "scaled close render: " + error);
                const auto actual = read_pixels(pkg_fbo);
                require(count_visible(actual) > 500, "scaled close empty");
                verify_golden("close-scale15-mid", actual);

                auto snapshot = scaled_src;
                snapshot.snapshot_sampling =
                    s::IsolatedSnapshotSampling{{pw + 8, ph + 8}, {4, 4}, {4, 4, pw, ph}};
                require(scaled.render_window(
                            snapshot, scaled_target, s::WindowDrawMode::Replay, tick, error),
                    "scaled snapshot replay: " + error);
                const auto replay_px = read_pixels(pkg_fbo);
                const auto delta = golden_image::compare_rgba(
                    actual.data(), replay_px.data(), std::size_t(CANVAS_W) * CANVAS_H, 3);
                require(
                    delta.outliers == 0 && delta.max_delta <= 3, "scaled snapshot replay drifted");
                saw_golden = true;
            }
        }
        glDeleteTextures(1, &scaled_tex);
        require(saw_golden, "scaled close missed golden");
    }

    void check_visual_continuation(s::Program &program, GLuint pkg_fbo, GLuint pkg_tex) {
        std::string error;
        s::Instance visual;
        require(visual.initialize_continuation(program, 1, CANVAS_W, CANVAS_H, error), error);
        s::Target visual_target{pkg_fbo, pkg_tex, CANVAS_W, CANVAS_H};
        visual_target.clear_before_render = true;

        HyprimateContinuationScreenV1 screen{1, 0, DT, CANVAS_W, CANVAS_H, {0, 0}};
        const HyprimateContinuationOutputV1 output{{0, 0, 960, 640}, 1, 11, 0, 1};
        HyprimateContinuationFrameResultV1 result{};
        std::array<HyprimateContinuationDrawV1, 1> draws{};

        // Empty update must complete immediately with zero draws and zero uploads.
        const auto empty_uploads = visual.statistics().upload_bytes;
        require(visual.update_continuation(screen, output, {}, visual_target, result, draws, error),
            "empty continuation update: " + error);
        require(result.status == HyprimateContinuationComplete && result.draw_count == 0,
            "empty continuation produced unexpected draw");
        require(
            visual.statistics().upload_bytes == empty_uploads, "empty continuation uploaded bytes");
        require(visual.accept_continuation(screen.tick), "empty continuation acceptance");

        // Feed a real Close burn record into the continuation and advance to mid-aftermath.
        BurnGroundRecord record{};
        record.event = HyprimateClose;
        record.seed_lo = 71;
        record.flags = HyprimateWindowWorkspaceVisible | HyprimateWindowDying;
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

        bool saw_aftermath = false;
        bool completed = false;
        for (unsigned tick = 2; tick <= 600; ++tick) {
            screen.tick = tick;
            screen.elapsed_s = (tick - 1) * DT;
            s::ContinuationInput input{71, .6F, 11, std::as_bytes(std::span(&record, 1))};
            const std::span<const s::ContinuationInput> inputs =
                tick <= 10 ? std::span(&input, 1) : std::span<const s::ContinuationInput>{};
            require(visual.update_continuation(
                        screen, output, inputs, visual_target, result, draws, error),
                "continuation update: " + error);
            if (result.status == HyprimateContinuationComplete) {
                completed = true;
                break;
            }
            require(
                result.status == HyprimateContinuationRunning, "unexpected continuation status");
            if (result.draw_count > 0) {
                require(visual.render_continuation(0, visual_target, error),
                    "continuation render: " + error);
            }
            if (tick == 10) {
                require(result.draw_count == 1 && draws[0].count > 0 &&
                            draws[0].placement == HyprimateContinuationPostWallpaper,
                    "aftermath did not produce post-wallpaper draw");
                const auto pixels = read_pixels(pkg_fbo);
                require(count_visible(pixels) > 200, "aftermath draw unexpectedly transparent");

                // Clip containment and vertical orientation checks.
                const auto &clip = draws[0].clip;
                for (unsigned y = 0; y < CANVAS_H; ++y) {
                    for (unsigned x = 0; x < CANVAS_W; ++x) {
                        if (x < clip[0] || y < clip[1] || x >= clip[0] + clip[2] ||
                            y >= clip[1] + clip[3]) {
                            require(pixels[((CANVAS_H - 1 - y) * CANVAS_W + x) * 4 + 3] == 0,
                                "aftermath escaped its draw clip");
                        }
                    }
                }
                std::uint64_t upper_alpha = 0, reflected_alpha = 0;
                for (unsigned scene_y = 24; scene_y < 90; ++scene_y) {
                    for (unsigned x = 25; x < 95; ++x) {
                        upper_alpha += pixels[((CANVAS_H - 1 - scene_y) * CANVAS_W + x) * 4 + 3];
                        reflected_alpha += pixels[(scene_y * CANVAS_W + x) * 4 + 3];
                    }
                }
                require(upper_alpha > reflected_alpha, "aftermath was vertically reflected");
                verify_golden("ground-visual-aftermath", pixels);
                saw_aftermath = true;
            }
            require(visual.accept_continuation(tick), "continuation accept failed");
        }
        require(saw_aftermath && completed, "visual continuation did not render and complete");
    }
}  // namespace

int main(int argc, char *const *argv) try {
    bool require_es30 = false;
    if (argc < 2) {
        std::fprintf(
            stderr, "usage: burn-package-tests EFFECT.json [--require-es30] [--update-golden]\n");
        return 2;
    }
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--require-es30")
            require_es30 = true;
        else if (arg == "--update-golden")
            g_update_golden = true;
        else {
            std::fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    const gl_harness::CContext context(CANVAS_W, CANVAS_H);
    if (!context.valid()) return 77;
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    std::printf(
        "Burn package: %s | %s\n", version ? version : "unknown", renderer ? renderer : "unknown");
    if (renderer != nullptr) {
        const std::string_view r(renderer);
        g_software_renderer = r.find("llvmpipe") != std::string_view::npos ||
                              r.find("softpipe") != std::string_view::npos;
    }
    if (require_es30 && (!version || !std::string_view(version).starts_with("OpenGL ES 3.0 "))) {
        std::fprintf(stderr, "Mesa lane requires genuine GLES 3.0\n");
        return 1;
    }

    auto loaded = s::load_package(argv[1]);
    require(bool(loaded), loaded ? "" : loaded.error());
    require(loaded->supports(s::Event::Open) && loaded->supports(s::Event::Close) &&
                loaded->supports(s::Event::Move) && loaded->supports(s::Event::Resize),
        "Burn manifest missing events");
    require(loaded->window_lifecycle && loaded->window_lifecycle->settle_open_fade,
        "Burn manifest missing settle_open_fade");
    auto defaults = s::parameter_values(*loaded);
    require(bool(defaults), defaults ? "" : defaults.error());

    s::Program program;
    std::string error;
    require(
        program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress), error);
    require((*defaults)[param_index(program, "scorch_opacity")].numbers[0] == 0.F,
        "default window scorch must be disabled");

    std::vector<unsigned char> image(WIDTH * HEIGHT * 4);
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            const unsigned i = (y * WIDTH + x) * 4;
            const unsigned alpha = 96 + (x * 7 + y * 11) % 160;
            image[i] = static_cast<unsigned char>((30 + 2 * x) * alpha / 255);
            image[i + 1] = static_cast<unsigned char>((25 + 3 * y) * alpha / 255);
            image[i + 2] = static_cast<unsigned char>((40 + x + y) * alpha / 255);
            image[i + 3] = static_cast<unsigned char>(alpha);
        }
    }
    const GLuint src = make_texture(WIDTH, HEIGHT, image.data());
    const GLuint pkg_tex = make_texture(CANVAS_W, CANVAS_H);
    const GLuint pkg_fbo = make_framebuffer(pkg_tex);

    check_open_and_rounding(program, *defaults, src, image, pkg_fbo, pkg_tex);
    const auto curl_frame =
        run_close_variant(program, *defaults, src, pkg_fbo, pkg_tex, false, 0, "close-curl-mid");
    const auto consume_frame =
        run_close_variant(program, *defaults, src, pkg_fbo, pkg_tex, true, 0, "close-consume-mid");
    require(count_changed(curl_frame, consume_frame) > 100,
        "Burn curl and consume did not visibly differ");
    // Larger dense-debris fixture so flakes and wind-blown embers are abundant.
    {
        constexpr unsigned DW = 192, DH = 128;
        std::vector<unsigned char> dense_img(DW * DH * 4);
        for (unsigned y = 0; y < DH; ++y) {
            for (unsigned x = 0; x < DW; ++x) {
                const auto i = (y * DW + x) * 4;
                const unsigned a = 140 + (x * 5 + y * 9) % 116;
                dense_img[i] = static_cast<unsigned char>((40 + x) * a / 255);
                dense_img[i + 1] = static_cast<unsigned char>((30 + y) * a / 255);
                dense_img[i + 2] = static_cast<unsigned char>((60 + (x + y) / 2) * a / 255);
                dense_img[i + 3] = static_cast<unsigned char>(a);
            }
        }
        const GLuint dense_src = make_texture(DW, DH, dense_img.data());
        const auto dense_natural = run_close_variant(
            program, *defaults, dense_src, pkg_fbo, pkg_tex, false, 0, "", DW, DH, 56, true);
        const auto dense_wind = run_close_variant(program,
            *defaults,
            dense_src,
            pkg_fbo,
            pkg_tex,
            false,
            3,
            "close-wind-mid",
            DW,
            DH,
            56,
            true);
        glDeleteTextures(1, &dense_src);
        require(count_changed(dense_natural, dense_wind) > 20,
            "Burn wind debris direction did not visibly differ from natural");
    }
    check_scaled_close_and_alignment(program, *defaults, image, pkg_fbo, pkg_tex);
    check_visual_continuation(program, pkg_fbo, pkg_tex);

    glDeleteFramebuffers(1, &pkg_fbo);
    glDeleteTextures(1, &pkg_tex);
    glDeleteTextures(1, &src);
    require(glGetError() == GL_NO_ERROR, "GLES error left by Burn package tests");
    std::puts(
        "Burn package passed golden, Open/rim/rounding, Close curl/consume/wind, scale 1.5, and "
        "visual aftermath checks");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "burn-package-tests: %s\n", e.what());
    return 1;
}

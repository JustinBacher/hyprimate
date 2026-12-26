#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "hyprimate_window_v1.h"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/WindowAnimationFacts.hpp"
#include "window/construction/ConstructionCloseSite.hpp"
#include "window/construction/ConstructionMotionSite.hpp"
#include "window/construction/ConstructionPublication.hpp"
#include "window/construction/ConstructionSite.hpp"

namespace {
    namespace s = hyprimate::shader;
    using namespace hyprimate;

    constexpr unsigned W = 440, H = 300, OUT_W = 640, OUT_H = 440;
    constexpr float ORIGIN_X = 100.F, ORIGIN_Y = 70.F;
    constexpr double DT = 1.0 / 64.0, DURATION = 1.5;
    constexpr std::uint64_t SEED = 0x0fedcba987654321ULL;
    constexpr Box BODY{300, 210, W, H}, SCREEN{0, 0, 1280, 960};

    bool g_update_golden = false;
    bool g_software_renderer = false;

    void require(bool value, const std::string &message) {
        if (!value) throw std::runtime_error(message);
    }

    void put(double (&v)[4], Box b) {
        v[0] = b.x;
        v[1] = b.y;
        v[2] = b.w;
        v[3] = b.h;
    }

    HyprimateWindowObservationV1 observation(unsigned tick) {
        HyprimateWindowObservationV1 o{};
        o.tick = tick;
        o.acquisition_seed = 7;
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
        put(o.body, BODY);
        put(o.capture, BODY);
        put(o.goal_body, BODY);
        put(o.rest_capture, BODY);
        put(o.screen, SCREEN);
        put(o.work_area, SCREEN);
        return o;
    }

    bool is_identity_batch(const ConstructionBatch &batch, unsigned w = W, unsigned h = H) {
        if (batch.count != 1) return false;
        const auto &q = batch.quads[0];
        return q.surface == ConstructionSurface::Client && q.origin == std::array{0.F, 0.F, 0.F} &&
               q.u == std::array{float(w), 0.F, 0.F} && q.v == std::array{0.F, float(h), 0.F} &&
               q.uv == std::array{0.F, 0.F, float(w), float(h)} &&
               q.tint == std::array<unsigned char, 4>{255, 255, 255, 255};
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
        // (measured: mean=0.0005..0.1158, outliers(>4)=0..1 / 281600 px). Thin rotated
        // quad/mesh edges can flip ownership on single exact-center pixels (max=255 on 1 px).
        return {.max_delta = 255,
            .mean_delta = 0.25,
            .outlier_threshold = 4,
            .max_outliers = 16,
            .exact_alpha = false};
    }

    void verify_golden(const std::string &name, const std::vector<std::uint8_t> &pixels) {
        const auto path = std::filesystem::path(CONSTRUCTION_GOLDEN_DIR) / (name + ".png");
        require(golden_image::verify_or_update(path,
                    OUT_W,
                    OUT_H,
                    pixels.data(),
                    golden_tolerance(),
                    g_update_golden,
                    name.c_str()),
            "golden mismatch: " + name);
    }

    std::size_t count_visible(const std::vector<std::uint8_t> &pixels) {
        std::size_t visible = 0;
        for (std::size_t i = 3; i < pixels.size(); i += 4) visible += pixels[i] != 0;
        return visible;
    }

    std::size_t count_changed(
        const std::vector<std::uint8_t> &a, const std::vector<std::uint8_t> &b) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < a.size(); i += 4) {
            count += std::max({std::abs(int(a[i]) - int(b[i])),
                         std::abs(int(a[i + 1]) - int(b[i + 1])),
                         std::abs(int(a[i + 2]) - int(b[i + 2])),
                         std::abs(int(a[i + 3]) - int(b[i + 3]))}) > 2;
        }
        return count;
    }

    struct Canvas {
        GLuint src_texture = 0;
        GLuint out_texture = 0;
        GLuint framebuffer = 0;
        unsigned src_w = 0;
        unsigned src_h = 0;

        explicit Canvas(unsigned width = W, unsigned height = H) : src_w(width), src_h(height) {
            glGenTextures(1, &src_texture);
            glGenTextures(1, &out_texture);
            for (const auto &[tex, tw, th] :
                {std::tuple{src_texture, width, height}, std::tuple{out_texture, OUT_W, OUT_H}}) {
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, tw, th);
            }
            std::vector<std::uint8_t> pixels(width * height * 4);
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const unsigned a = (x < 24 && y < 20) ? 0 : 120 + (x * 7 + y * 13) % 136;
                    const auto i = (y * width + x) * 4;
                    pixels[i] = static_cast<std::uint8_t>(((x * 3 + 45) % 256) * a / 255);
                    pixels[i + 1] = static_cast<std::uint8_t>(((y * 5 + 60) % 256) * a / 255);
                    pixels[i + 2] = static_cast<std::uint8_t>(((x + y * 3 + 90) % 256) * a / 255);
                    pixels[i + 3] = static_cast<std::uint8_t>(a);
                }
            }
            glBindTexture(GL_TEXTURE_2D, src_texture);
            glTexSubImage2D(
                GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_texture, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "incomplete construction test framebuffer");
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        ~Canvas() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &src_texture);
            glDeleteTextures(1, &out_texture);
        }
        Canvas(const Canvas &) = delete;
        Canvas &operator=(const Canvas &) = delete;

        s::Source source() const {
            return s::Source{src_texture, src_w, src_h};
        }
        s::Target target(float ox = ORIGIN_X, float oy = ORIGIN_Y, bool blur_mask = false) const {
            return s::Target{.framebuffer = framebuffer,
                .texture = out_texture,
                .width = OUT_W,
                .height = OUT_H,
                .domain = {-ox / float(src_w),
                    -oy / float(src_h),
                    float(OUT_W) / float(src_w),
                    float(OUT_H) / float(src_h)},
                .clear_before_render = true,
                .blur_mask = blur_mask};
        }
        std::vector<std::uint8_t> read() const {
            std::vector<std::uint8_t> result(OUT_W * OUT_H * 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, OUT_W, OUT_H, GL_RGBA, GL_UNSIGNED_BYTE, result.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            return result;
        }
    };

    void init_program(s::Program &program,
        const std::filesystem::path &manifest,
        const std::string &overrides = {}) {
        auto package = s::load_package(manifest.string());
        require(bool(package), package ? "" : package.error());
        auto values = overrides.empty() ? s::parameter_values(*package)
                                        : s::parameter_values(*package, overrides);
        require(bool(values), values ? "" : values.error());
        std::string error;
        require(program.initialize_window(std::move(*package), *values, error, eglGetProcAddress),
            "initialize " + manifest.string() + ": " + error);
    }

    s::Frame make_frame(unsigned tick, s::Event event, float w, float h, float scale = 1.F) {
        s::Frame frame{};
        frame.tick = tick;
        frame.seed = SEED;
        frame.event = event;
        frame.elapsed = float(tick * DT);
        frame.duration = float(DURATION);
        frame.delta = float(DT);
        frame.width = w;
        frame.height = h;
        frame.scale = scale;
        return frame;
    }

    void check_manifest_contracts(const std::filesystem::path &unified_path) {
        auto unified = s::load_package(unified_path.string());
        require(bool(unified), unified ? "" : unified.error());
        require(unified->supports(s::Event::Open) && unified->supports(s::Event::Move) &&
                    unified->supports(s::Event::Resize) && unified->supports(s::Event::Close),
            "unified Construction manifest missing required events");
        require(unified->blur_mask && unified->window_lifecycle &&
                    unified->window_lifecycle->mapped_blur &&
                    unified->window_lifecycle->drive_body &&
                    unified->window_lifecycle->settle_open_fade &&
                    unified->window_lifecycle->output_layout &&
                    unified->window_lifecycle->partial_close_source,
            "unified Construction manifest missing lifecycle capabilities");

        // Verify all individual companion manifests load and initialize cleanly too.
        const auto dir = unified_path.parent_path();
        for (const auto *name :
            {"effect.json", "effect-crew-carry.json", "effect-resize.json", "effect-close.json"}) {
            s::Program companion;
            init_program(companion, dir / name);
        }
    }

    void check_open(const std::filesystem::path &unified_path) {
        s::Program program;
        init_program(program, unified_path);
        auto defaults = s::parameter_values(program.package());
        auto hidden_values = s::parameter_values(program.package(), R"({"worker_size":0})");
        require(bool(defaults) && bool(hidden_values), "open parameter values missing");

        Canvas canvas;
        std::string error;
        s::Instance instance;
        s::Instance hidden_instance;
        require(instance.initialize(program, W, H, error), error);
        require(hidden_instance.initialize(program, W, H, error), error);
        instance.profile_wasm(true);

        ConstructionSite native;
        native.build(BODY, BODY, SCREEN, SEED, DURATION);
        require(native.active(), "native ConstructionSite inactive");

        bool saw_draw = false, saw_golden = false, replayed = false, completed = false;
        std::vector<std::uint8_t> golden_pixels;
        std::vector<std::uint8_t> hidden_pixels;

        for (unsigned tick = 1; tick <= 220; ++tick) {
            auto o = observation(tick);
            animation::Step step{};
            step.elapsed = DT;
            step.capture = BODY;
            native.step(step);
            const auto expected = !native.active()                    ? HyprimateWindowComplete
                                  : is_identity_batch(native.batch()) ? HyprimateWindowNative
                                                                      : HyprimateWindowDraw;
            HyprimateWindowStepResultV1 result{};
            require(instance.observe_window(o, *defaults, result, error),
                "open observe tick " + std::to_string(tick) + ": " + error);
            require(result.status == expected,
                "open lifecycle mismatch at tick " + std::to_string(tick));

            HyprimateWindowStepResultV1 hidden_result{};
            require(hidden_instance.observe_window(o, *hidden_values, hidden_result, error),
                "hidden open observe: " + error);

            if (expected == HyprimateWindowComplete) {
                completed = true;
                break;
            }
            if (expected != HyprimateWindowDraw) continue;
            saw_draw = true;

            o.phase = HyprimateWindowProject;
            o.delta_s = 0;
            const auto frame = make_frame(tick, s::Event::Open, float(W), float(H));
            require(instance.project_window(o, frame, error), "open project: " + error);
            const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->tick == tick, "missing open staged pose");

            if (tick == 1) {
                require(
                    !instance.render_window(
                        canvas.source(), canvas.target(), s::WindowDrawMode::Replay, tick, error),
                    "uncommitted open replay admitted");
            }
            if (tick == 36) {
                require(
                    instance.render_window(
                        canvas.source(), canvas.target(), s::WindowDrawMode::Owner, tick, error),
                    "open owner render: " + error);
                golden_pixels = canvas.read();
                require(count_visible(golden_pixels) > 2000, "open mid frame unexpectedly empty");
                verify_golden("open-mid", golden_pixels);
                saw_golden = true;

                // Committed replay must be byte-identical with zero uploads and zero WASM calls.
                const auto uploads = instance.statistics().upload_bytes;
                const auto calls = instance.wasm_statistics().host_calls;
                require(
                    instance.render_window(
                        canvas.source(), canvas.target(), s::WindowDrawMode::Replay, tick, error),
                    "open committed replay: " + error);
                require(instance.statistics().upload_bytes == uploads &&
                            instance.wasm_statistics().host_calls == calls,
                    "open replay mutated guest or uploaded data");
                require(canvas.read() == golden_pixels, "open replay pixels drifted");
                require(!instance.render_window(canvas.source(),
                            canvas.target(),
                            s::WindowDrawMode::Replay,
                            tick + 1,
                            error),
                    "wrong-tick open replay admitted");
                replayed = true;

                if (hidden_result.status == HyprimateWindowDraw) {
                    require(hidden_instance.project_window(o, frame, error),
                        "hidden open project: " + error);
                    require(hidden_instance.render_window(canvas.source(),
                                canvas.target(),
                                s::WindowDrawMode::Owner,
                                tick,
                                error),
                        "hidden open render: " + error);
                    hidden_pixels = canvas.read();
                }
            }
        }
        require(saw_draw && saw_golden && replayed && completed,
            "open test missed draw, golden, replay, or completion");
        require(!hidden_pixels.empty() && count_changed(golden_pixels, hidden_pixels) > 50,
            "worker_size=0 did not visibly suppress open crew artwork");

        // Body outside capture must be declined.
        {
            s::Instance rejected;
            require(rejected.initialize(program, W, H, error), error);
            auto o = observation(1);
            Box bad = BODY;
            bad.x -= 10;
            put(o.goal_body, bad);
            HyprimateWindowStepResultV1 result{};
            require(!rejected.observe_window(o, *defaults, result, error),
                "open accepted goal_body outside capture");
        }

        // Fractional scale 1.5 Open golden & lifecycle completion.
        {
            constexpr double SCALE = 1.5;
            constexpr unsigned LOG_W = 400, LOG_H = 280;
            constexpr unsigned DEV_W = 600, DEV_H = 420;
            constexpr Box LOG_BODY{300, 210, LOG_W, LOG_H};
            Canvas scaled_canvas(DEV_W, DEV_H);
            s::Instance scaled;
            require(scaled.initialize(program, DEV_W, DEV_H, error), error);
            bool scaled_golden = false, scaled_done = false;
            for (unsigned tick = 1; tick <= 220; ++tick) {
                auto o = observation(tick);
                o.scale = SCALE;
                put(o.body, LOG_BODY);
                put(o.capture, LOG_BODY);
                put(o.goal_body, LOG_BODY);
                put(o.rest_capture, LOG_BODY);
                HyprimateWindowStepResultV1 result{};
                require(scaled.observe_window(o, *defaults, result, error),
                    "scale 1.5 open observe: " + error);
                if (result.status == HyprimateWindowComplete) {
                    scaled_done = true;
                    break;
                }
                if (result.status == HyprimateWindowDraw && tick == 36) {
                    o.phase = HyprimateWindowProject;
                    o.delta_s = 0;
                    const auto frame =
                        make_frame(tick, s::Event::Open, float(DEV_W), float(DEV_H), float(SCALE));
                    require(scaled.project_window(o, frame, error), "scale 1.5 project: " + error);
                    require(scaled.render_window(scaled_canvas.source(),
                                scaled_canvas.target(20.F, 10.F),
                                s::WindowDrawMode::Owner,
                                tick,
                                error),
                        "scale 1.5 render: " + error);
                    const auto pixels = scaled_canvas.read();
                    require(count_visible(pixels) > 2000, "scale 1.5 open frame empty");
                    verify_golden("open-scale15", pixels);
                    scaled_golden = true;
                }
            }
            require(scaled_golden && scaled_done, "scale 1.5 open did not draw and complete");
        }
    }

    std::vector<std::uint8_t> check_move_transport(const std::filesystem::path &unified_path,
        construction::TransportVariant variant,
        int transport_param,
        const std::string &golden_name,
        bool check_blur_matte) {
        const auto overrides = "{\"transport\":" + std::to_string(transport_param) + "}";
        s::Program program;
        init_program(program, unified_path, overrides);
        auto values = s::parameter_values(program.package(), overrides);
        require(bool(values), "move parameter values missing");

        constexpr Box OWNER{-30, -20, 1340, 1000}, NEIGHBOUR{-550, -20, 400, 1000};
        constexpr std::array OUTPUTS{NEIGHBOUR, OWNER};
        HyprimateWindowOutputLayoutV1 layout{};
        put(layout.owner, OWNER);
        layout.count = OUTPUTS.size();
        for (std::size_t i = 0; i < OUTPUTS.size(); ++i) put(layout.boxes[i], OUTPUTS[i]);

        Canvas canvas;
        std::string error;
        s::Instance instance;
        require(instance.initialize(program, W, H, error), error);
        construction::MotionSite native(7, variant);

        Box previous = BODY;
        bool saw_draw = false, saw_golden = false, completed = false;
        std::vector<std::uint8_t> golden_pixels;

        for (unsigned tick = 1; tick <= 600; ++tick) {
            Box body = BODY;
            body.x += tick <= 30 ? 2 * double(tick) : 60.0;
            auto o = observation(tick);
            o.event = HyprimateMove;
            o.flags = HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible;
            if (tick == 1) o.flags |= HyprimateWindowEventEntry;
            if (tick <= 65) o.flags |= HyprimateWindowMoveHeld;
            put(o.body, body);
            put(o.capture, body);
            animation::Step step{};
            step.elapsed = DT;
            step.body = body;
            step.capture = body;
            step.screen = SCREEN;
            step.work_area = SCREEN;
            step.movement_enabled = true;
            step.held = tick <= 65;
            step.visible_output_owner = OWNER;
            step.visible_outputs = OUTPUTS;
            if (body.x != previous.x) {
                o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                                 HyprimateWindowCaptureChanged;
                o.sample_s = DT;
                put(o.motion_from_body, previous);
                put(o.motion_from_capture, previous);
                put(o.motion_body, body);
                put(o.motion_capture, body);
                step.motion = animation::Motion{.from_body = previous,
                    .from_capture = previous,
                    .body = body,
                    .capture = body,
                    .translated = true,
                    .capture_changed = true,
                    .sample_seconds = DT};
            }
            const auto expected = native.advance(step);
            require(!expected.interrupted, "native move interrupted");
            HyprimateWindowStepResultV1 result{};
            const bool observed =
                variant == construction::TransportVariant::CrewCarry
                    ? instance.observe_window(o, *values, result, error)
                    : instance.observe_window_with_output_layout(o, *values, result, error, layout);
            require(observed, "move observe: " + error);
            const auto want = !expected.running              ? HyprimateWindowComplete
                              : expected.native_presentation ? HyprimateWindowNative
                                                             : HyprimateWindowDraw;
            require(result.status == want && result.action == HyprimateWindowActionNone,
                "move lifecycle mismatch at tick " + std::to_string(tick));
            previous = body;
            if (!expected.running) {
                completed = true;
                break;
            }
            if (expected.native_presentation) continue;
            saw_draw = true;

            const bool want_golden =
                !saw_golden && (variant == construction::TransportVariant::Crane
                                       ? (tick >= 45 && native.batch().count >= 4)
                                       : tick == 28);
            if (want_golden) {
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const auto frame = make_frame(tick, s::Event::Move, float(W), float(H));
                require(instance.project_window(o, frame, error), "move project: " + error);
                const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
                require(pose && pose->tick == tick, "missing move staged pose");
                const std::array bounds{
                    expected.bounds.x, expected.bounds.y, expected.bounds.w, expected.bounds.h};
                for (unsigned i = 0; i < 4; ++i) {
                    require(
                        std::abs(pose->pose.bounds[i] - bounds[i]) < .002, "move bounds mismatch");
                }
                const float draw_x = ORIGIN_X + float(body.x - BODY.x) * 0.5F;
                require(instance.render_window(canvas.source(),
                            canvas.target(draw_x, ORIGIN_Y),
                            s::WindowDrawMode::Owner,
                            tick,
                            error),
                    "move render: " + error);
                golden_pixels = canvas.read();
                require(count_visible(golden_pixels) > 2000, "move frame unexpectedly empty");
                verify_golden(golden_name, golden_pixels);
                saw_golden = true;

                if (check_blur_matte) {
                    require(instance.render_window(canvas.source(),
                                canvas.target(draw_x, ORIGIN_Y, true),
                                s::WindowDrawMode::Replay,
                                tick,
                                error),
                        "move blur mask replay: " + error);
                    const auto matte = canvas.read();
                    require(count_visible(matte) > 2000, "move blur matte empty");
                    require(count_changed(golden_pixels, matte) > 200,
                        "blur matte did not separate client shape from artwork/color");
                    verify_golden("blur-shape-matte", matte);

                    // Rendering matte must not perturb subsequent color replay.
                    require(instance.render_window(canvas.source(),
                                canvas.target(draw_x, ORIGIN_Y, false),
                                s::WindowDrawMode::Replay,
                                tick,
                                error),
                        "move post-matte color replay: " + error);
                    require(canvas.read() == golden_pixels,
                        "blur matte perturbed subsequent color replay");
                }
            }
        }
        require(saw_draw && saw_golden && completed,
            "move transport " + golden_name + " missed draw, golden, or completion");
        return golden_pixels;
    }

    void check_move_policies_and_fractional(const std::filesystem::path &unified_path) {
        std::string error;
        // transport=0 opts out of Move and Resize cleanly.
        {
            s::Program program;
            init_program(program, unified_path, R"({"transport":0})");
            auto values = s::parameter_values(program.package(), R"({"transport":0})");
            for (const auto ev : {HyprimateMove, HyprimateResize}) {
                s::Instance inst;
                require(inst.initialize(program, W, H, error), error);
                auto o = observation(1);
                o.event = ev;
                o.flags = HyprimateWindowEventEntry | HyprimateWindowMovementEnabled |
                          HyprimateWindowWorkspaceVisible;
                o.motion_flags =
                    HyprimateWindowMotionSample | HyprimateWindowCaptureChanged |
                    (ev == HyprimateMove ? HyprimateWindowTranslated : HyprimateWindowResized);
                o.sample_s = DT;
                put(o.motion_from_body, BODY);
                put(o.motion_from_capture, BODY);
                Box changed = BODY;
                if (ev == HyprimateMove)
                    changed.x += 8;
                else
                    changed.w += 8;
                put(o.body, changed);
                put(o.capture, changed);
                put(o.motion_body, changed);
                put(o.motion_capture, changed);
                HyprimateWindowStepResultV1 res{};
                require(inst.observe_window(o, *values, res, error) &&
                            res.status == HyprimateWindowComplete &&
                            res.action == HyprimateWindowActionNone,
                    "transport=0 failed to opt out");
            }
        }
        // Crane and piece_by_piece Move decline without output_layout.
        {
            s::Program program;
            init_program(program, unified_path);
            for (const auto *params : {R"({"transport":2})", R"({"transport":3})"}) {
                auto values = s::parameter_values(program.package(), params);
                s::Instance inst;
                require(inst.initialize(program, W, H, error), error);
                auto o = observation(1);
                o.event = HyprimateMove;
                o.flags = HyprimateWindowEventEntry | HyprimateWindowMovementEnabled |
                          HyprimateWindowWorkspaceVisible | HyprimateWindowMoveHeld;
                o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowCaptureChanged |
                                 HyprimateWindowTranslated;
                o.sample_s = DT;
                put(o.motion_from_body, BODY);
                put(o.motion_from_capture, BODY);
                Box moved = BODY;
                moved.x += 8;
                put(o.body, moved);
                put(o.capture, moved);
                put(o.motion_body, moved);
                put(o.motion_capture, moved);
                HyprimateWindowStepResultV1 res{};
                require(!inst.observe_window(o, *values, res, error),
                    "alternate Move admitted without output_layout");
            }
        }
        // Stationary-held Move entry defers natively without faulting; live fractional Move works.
        {
            s::Program program;
            init_program(program, unified_path);
            auto values = s::parameter_values(program.package());
            s::Instance inst;
            require(inst.initialize(program, W, H, error), error);
            auto o = observation(1);
            o.event = HyprimateMove;
            o.flags = HyprimateWindowEventEntry | HyprimateWindowMovementEnabled |
                      HyprimateWindowWorkspaceVisible | HyprimateWindowMoveHeld;
            HyprimateWindowStepResultV1 res{};
            require(
                inst.observe_window(o, *values, res, error) && res.status == HyprimateWindowNative,
                "stationary held move entry faulted");

            // Fractional Move drag.
            s::Instance frac;
            require(frac.initialize(program, W, H, error), error);
            Box prev = BODY;
            prev.x += .25;
            prev.y += .5;
            bool drew = false, done = false;
            for (unsigned tick = 1; tick <= 350; ++tick) {
                Box cur = prev;
                if (tick > 1 && tick <= 25) {
                    cur.x += 2.5;
                    cur.y += .75;
                }
                auto fobs = observation(tick);
                fobs.event = HyprimateMove;
                fobs.flags = HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible |
                             (tick == 1 ? HyprimateWindowEventEntry : 0) |
                             (tick <= 60 ? HyprimateWindowMoveHeld : 0);
                put(fobs.body, cur);
                put(fobs.capture, cur);
                if (cur.x != prev.x || cur.y != prev.y) {
                    fobs.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                                        HyprimateWindowCaptureChanged;
                    fobs.sample_s = DT;
                    put(fobs.motion_from_body, prev);
                    put(fobs.motion_from_capture, prev);
                    put(fobs.motion_body, cur);
                    put(fobs.motion_capture, cur);
                }
                require(frac.observe_window(fobs, *values, res, error),
                    "fractional move observe failed: " + error);
                if (res.status == HyprimateWindowComplete) {
                    done = true;
                    break;
                }
                if (res.status == HyprimateWindowDraw) drew = true;
                prev = cur;
            }
            require(drew && done, "fractional move did not draw and complete");
        }
    }

    void check_resize(const std::filesystem::path &unified_path) {
        s::Program program;
        init_program(program, unified_path);
        auto values = s::parameter_values(program.package());
        std::string error;
        s::Instance instance;
        require(instance.initialize(program, W, H, error), error);
        construction::MotionSite native(7, construction::TransportVariant::CrewCarry);

        const auto captureFor = [](Box b) { return Box{b.x - 4, b.y - 6, b.w + 8, b.h + 12}; };
        Box previous = BODY;
        bool saw_draw = false, saw_golden = false, replayed = false, completed = false;
        for (unsigned tick = 1; tick <= 240; ++tick) {
            const int d = tick <= 20   ? int(tick)
                          : tick <= 45 ? 20 - int(tick - 20)
                          : tick <= 55 ? -5 + int(tick - 45)
                                       : 0;
            const Box body{BODY.x - d, BODY.y, BODY.w + d, BODY.h + d / 2};
            const Box cap = captureFor(body), old_cap = captureFor(previous);
            const bool moved = body.x != previous.x || body.w != previous.w || body.h != previous.h;
            auto o = observation(tick);
            o.event = HyprimateResize;
            o.flags = HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible;
            if (tick == 1) o.flags |= HyprimateWindowEventEntry;
            if (tick <= 65) o.flags |= HyprimateWindowResizeHeld;
            put(o.body, body);
            put(o.capture, cap);
            animation::Step step{};
            step.elapsed = DT;
            step.body = body;
            step.capture = cap;
            step.screen = SCREEN;
            step.work_area = SCREEN;
            step.movement_enabled = true;
            step.resize_held = tick <= 65;
            if (moved) {
                o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                                 HyprimateWindowResized | HyprimateWindowCaptureChanged;
                o.sample_s = DT;
                put(o.motion_from_body, previous);
                put(o.motion_from_capture, old_cap);
                put(o.motion_body, body);
                put(o.motion_capture, cap);
                step.motion = animation::Motion{.from_body = previous,
                    .from_capture = old_cap,
                    .body = body,
                    .capture = cap,
                    .translated = true,
                    .resized = true,
                    .capture_changed = true,
                    .sample_seconds = DT};
            }
            const auto expected = native.advance(step);
            require(!expected.interrupted, "native resize interrupted");
            HyprimateWindowStepResultV1 res{};
            require(instance.observe_window(o, *values, res, error), "resize observe: " + error);
            const auto want = !expected.running              ? HyprimateWindowComplete
                              : expected.native_presentation ? HyprimateWindowNative
                                                             : HyprimateWindowDraw;
            require(res.status == want && res.action == HyprimateWindowActionNone,
                "resize lifecycle mismatch at tick " + std::to_string(tick));
            previous = body;
            if (!expected.running) {
                completed = true;
                break;
            }
            if (expected.native_presentation) continue;
            saw_draw = true;

            if (tick == 20) {
                const unsigned cw = static_cast<unsigned>(cap.w);
                const unsigned ch = static_cast<unsigned>(cap.h);
                Canvas resize_canvas(cw, ch);
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const auto frame = make_frame(tick, s::Event::Resize, float(cw), float(ch));
                require(instance.project_window(o, frame, error), "resize project: " + error);
                const float ox = ORIGIN_X - float(cw - W) * 0.5F;
                const float oy = ORIGIN_Y - float(ch - H) * 0.5F;
                require(instance.render_window(resize_canvas.source(),
                            resize_canvas.target(ox, oy),
                            s::WindowDrawMode::Owner,
                            tick,
                            error),
                    "resize render: " + error);
                const auto pixels = resize_canvas.read();
                require(count_visible(pixels) > 2000, "resize frame empty");
                verify_golden("resize-stretch", pixels);
                saw_golden = true;

                const auto uploads = instance.statistics().upload_bytes;
                require(instance.render_window(resize_canvas.source(),
                            resize_canvas.target(ox, oy),
                            s::WindowDrawMode::Replay,
                            tick,
                            error),
                    "resize replay: " + error);
                require(
                    instance.statistics().upload_bytes == uploads && resize_canvas.read() == pixels,
                    "resize replay drifted or uploaded");
                replayed = true;
            }
        }
        require(saw_draw && saw_golden && replayed && completed,
            "resize missed draw, golden, replay, or completion");
    }

    void check_close(const std::filesystem::path &unified_path) {
        s::Program program;
        init_program(program, unified_path);
        auto values = s::parameter_values(program.package());
        std::string error;
        Canvas canvas;
        s::Instance instance;
        require(instance.initialize(program, W, H, error), error);

        const Box body{BODY.x + 6, BODY.y + 8, W - 12, H - 14};
        construction::CloseSite native;
        require(native.start(body, BODY, std::nullopt, SEED, DURATION), "native close rejected");

        bool saw_golden = false, completed = false;
        std::vector<std::uint8_t> early_pixels;
        std::vector<std::uint8_t> mid_pixels;
        for (unsigned tick = 1; tick <= 140; ++tick) {
            auto o = observation(tick);
            o.event = HyprimateClose;
            o.flags = HyprimateWindowDying | HyprimateWindowWorkspaceVisible;
            if (tick == 1) o.flags |= HyprimateWindowEventEntry;
            put(o.body, body);
            animation::Step step{};
            step.elapsed = DT;
            step.body = body;
            step.capture = BODY;
            step.screen = SCREEN;
            step.dying = true;
            const auto expected = native.advance(step);
            require(!expected.interrupted, "native close interrupted");
            HyprimateWindowStepResultV1 res{};
            require(instance.observe_window(o, *values, res, error), "close observe: " + error);
            require(
                res.status == (expected.running ? HyprimateWindowDraw : HyprimateWindowComplete) &&
                    res.action == HyprimateWindowActionNone,
                "close lifecycle mismatch");
            if (!expected.running) {
                completed = true;
                break;
            }
            if (tick == 2 || tick == 60) {
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const auto frame = make_frame(tick, s::Event::Close, float(W), float(H));
                require(instance.project_window(o, frame, error), "close project: " + error);
                require(
                    instance.render_window(
                        canvas.source(), canvas.target(), s::WindowDrawMode::Owner, tick, error),
                    "close render: " + error);
                if (tick == 2) {
                    early_pixels = canvas.read();
                } else {
                    mid_pixels = canvas.read();
                    require(count_visible(mid_pixels) > 500, "close mid fold empty");
                    require(count_changed(early_pixels, mid_pixels) > 200,
                        "close did not deform between tick 2 and tick 60");
                    verify_golden("close-fold", mid_pixels);
                    saw_golden = true;
                }
            }
        }
        require(saw_golden && completed, "close missed golden or completion");

        // All 11 invalid close admission gates + reframed capture rejection.
        for (unsigned invalid = 0; invalid < 11; ++invalid) {
            s::Instance denied;
            require(denied.initialize(program, W, H, error), error);
            auto o = observation(1);
            o.event = HyprimateClose;
            o.flags =
                HyprimateWindowEventEntry | HyprimateWindowDying | HyprimateWindowWorkspaceVisible;
            put(o.body, body);
            if (invalid == 0) o.previous_event = HyprimateOpen;
            if (invalid == 1) o.flags |= HyprimateWindowRetainedEventEntry;
            if (invalid == 2) o.scale = 0;
            if (invalid == 3) o.capture[0] = body.x + 1;
            if (invalid == 4) o.capture[0] = -1;
            if (invalid == 5) o.flags |= HyprimateWindowStalled;
            if (invalid == 6) o.flags &= ~HyprimateWindowDying;
            if (invalid == 7) o.flags |= HyprimateWindowWorkspaceMoving;
            if (invalid == 8) o.scale = -1;
            if (invalid == 9) o.capture[2] = 1;
            if (invalid == 10) o.flags &= ~HyprimateWindowEventEntry;
            HyprimateWindowStepResultV1 res{};
            require(!denied.observe_window(o, *values, res, error),
                "unsupported close gate " + std::to_string(invalid) + " accepted");
        }
        {
            s::Instance reframed;
            require(reframed.initialize(program, W, H, error), error);
            auto o = observation(1);
            o.event = HyprimateClose;
            o.flags =
                HyprimateWindowEventEntry | HyprimateWindowDying | HyprimateWindowWorkspaceVisible;
            put(o.body, body);
            HyprimateWindowStepResultV1 res{};
            require(reframed.observe_window(o, *values, res, error), "reframed init failed");
            o.tick = 2;
            o.flags &= ~HyprimateWindowEventEntry;
            o.capture[2] -= 1;
            require(!reframed.observe_window(o, *values, res, error), "reframed close accepted");
        }

        // Isolated snapshot sampling: surrounding magenta poison pixels outside the authorized
        // crop must never leak into the Close output.
        {
            constexpr unsigned PAD = 8;
            const unsigned tex_w = W + PAD * 2, tex_h = H + PAD * 2;
            std::vector<std::uint8_t> padded(tex_w * tex_h * 4);
            for (unsigned y = 0; y < tex_h; ++y) {
                for (unsigned x = 0; x < tex_w; ++x) {
                    const auto i = (y * tex_w + x) * 4;
                    const bool inside = x >= PAD && x < PAD + W && y >= PAD && y < PAD + H;
                    if (!inside) {
                        padded[i] = 255;
                        padded[i + 1] = 0;
                        padded[i + 2] = 255;
                        padded[i + 3] = 255;
                    } else {
                        padded[i] = 30;
                        padded[i + 1] = 150;
                        padded[i + 2] = 90;
                        padded[i + 3] = 200;
                    }
                }
            }
            GLuint padded_tex = 0;
            glGenTextures(1, &padded_tex);
            glBindTexture(GL_TEXTURE_2D, padded_tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA8,
                tex_w,
                tex_h,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                padded.data());
            s::Source isolated{padded_tex,
                tex_w,
                tex_h,
                {float(PAD) / float(tex_w),
                    float(PAD) / float(tex_h),
                    float(W) / float(tex_w),
                    float(H) / float(tex_h)}};

            s::Instance iso;
            require(iso.initialize(program, W, H, error), error);
            for (unsigned tick = 1; tick <= 24; ++tick) {
                auto o = observation(tick);
                o.event = HyprimateClose;
                o.flags = HyprimateWindowDying | HyprimateWindowWorkspaceVisible;
                if (tick == 1) o.flags |= HyprimateWindowEventEntry;
                put(o.body, body);
                HyprimateWindowStepResultV1 res{};
                require(iso.observe_window(o, *values, res, error), "iso close observe: " + error);
                if (tick == 24) {
                    o.phase = HyprimateWindowProject;
                    o.delta_s = 0;
                    const auto frame = make_frame(tick, s::Event::Close, float(W), float(H));
                    require(iso.project_window(o, frame, error), "iso close project: " + error);
                    require(iso.render_window(
                                isolated, canvas.target(), s::WindowDrawMode::Owner, tick, error),
                        "iso close render: " + error);
                    const auto pixels = canvas.read();
                    require(count_visible(pixels) > 500, "isolated close empty");
                    for (std::size_t i = 0; i < pixels.size(); i += 4) {
                        const bool poison = pixels[i + 3] > 0 && pixels[i] > 200 &&
                                            pixels[i + 1] < 40 && pixels[i + 2] > 200;
                        require(!poison, "isolated close leaked off-crop poison magenta texel");
                    }
                }
            }
            glDeleteTextures(1, &padded_tex);
        }
    }
}  // namespace

int main(int argc, char *const *argv) try {
    bool require_es30 = false;
    if (argc < 2) {
        std::fprintf(stderr,
            "usage: construction-package-tests EFFECT-UNIFIED.json [--require-es30] "
            "[--update-golden]\n");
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

    const gl_harness::CContext context(OUT_W, OUT_H);
    if (!context.valid()) return 77;
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    std::printf("Construction package: %s | %s\n",
        version ? version : "unknown",
        renderer ? renderer : "unknown");
    if (renderer != nullptr) {
        const std::string_view r(renderer);
        g_software_renderer = r.find("llvmpipe") != std::string_view::npos ||
                              r.find("softpipe") != std::string_view::npos;
    }
    if (require_es30 && (!version || !std::string_view(version).starts_with("OpenGL ES 3.0 "))) {
        std::fprintf(stderr, "Mesa lane requires genuine GLES 3.0\n");
        return 1;
    }

    const std::filesystem::path unified(argv[1]);
    check_manifest_contracts(unified);
    check_open(unified);
    const auto carry = check_move_transport(
        unified, construction::TransportVariant::CrewCarry, 1, "move-crew-carry", true);
    const auto crane = check_move_transport(
        unified, construction::TransportVariant::Crane, 2, "move-crane", false);
    const auto pieces = check_move_transport(
        unified, construction::TransportVariant::PieceByPiece, 3, "move-piece-by-piece", false);
    require(count_changed(carry, crane) > 200 && count_changed(carry, pieces) > 200 &&
                count_changed(crane, pieces) > 200,
        "Construction Move transports did not produce distinct visual output");
    check_move_policies_and_fractional(unified);
    check_resize(unified);
    check_close(unified);

    require(glGetError() == GL_NO_ERROR, "GLES error left by Construction package tests");
    std::puts(
        "Construction unified package passed golden, Open/Move/Resize/Close, blur matte, "
        "isolated crop, and replay checks");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "construction-package-tests: %s\n", e.what());
    return 1;
}

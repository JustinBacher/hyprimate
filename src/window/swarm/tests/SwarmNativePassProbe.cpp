// One-shot private compositor probe. It reads only its own synthetic offscreen work buffer.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <span>
#include <string>
#include <vector>
#include <string_view>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <lua.hpp>
#include <nlohmann/json.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>

#include "gl/NativeFramebuffer.hpp"
#include "gl/RawGlBracket.hpp"
#include "gl/Storage.hpp"
#include "window/hyprland/HyprAnimationCanvas.hpp"
#include "window/shared/SheetResources.hpp"
#include "window/swarm/SwarmStyle.hpp"
#include "SwarmAcceptanceFixture.hpp"
#include "SwarmAcceptanceStats.hpp"

namespace {
    namespace s = hyprimate::shader;
    namespace f = swarm_acceptance_fixture;
    using hyprimate::Box;
    using Clock = std::chrono::steady_clock;
    using Json = nlohmann::json;
    constexpr const char *PASS_NAME = "swarm-native-acceptance-probe";
    CHyprSignalListener stage;
    bool armed = false;
    std::string package_path, output_path, requested_backend;
    Json report;

    void require(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    std::vector<std::uint8_t> synthetic_pixels(unsigned WIDTH, unsigned HEIGHT) {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool transparent = (x < WIDTH / 4 && y < HEIGHT / 5) ||
                    (x > 3 * WIDTH / 4 && y > 4 * HEIGHT / 5);
                const unsigned alpha = transparent ? 0U :
                    ((x + 3 * y) % 7 == 0 ? 255U : 64U + ((17 * x + 29 * y) % 191));
                const std::array channels{31U + ((13 * x + 7 * y) % 224),
                    19U + ((5 * x + 23 * y) % 232), 37U + ((19 * x + 11 * y) % 218)};
                const auto offset = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
                for (unsigned c = 0; c < 3; ++c)
                    pixels[offset + c] = static_cast<std::uint8_t>((channels[c] * alpha + 127) / 255);
                pixels[offset + 3] = static_cast<std::uint8_t>(alpha);
            }
        }
        return pixels;
    }

    // Save exactly the read/pack state touched by the private readback.
    class ReadState {
      public:
        ReadState() {
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer);
            glGetIntegerv(GL_READ_BUFFER, &read_buffer);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
            for (std::size_t i = 0; i < names.size(); ++i) glGetIntegerv(names[i], &pack[i]);
        }
        ~ReadState() {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
            glReadBuffer(static_cast<GLenum>(read_buffer));
            glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack_buffer));
            for (std::size_t i = 0; i < names.size(); ++i) glPixelStorei(names[i], pack[i]);
        }
      private:
        static constexpr std::array<GLenum, 4> names{GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH,
            GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
        GLint framebuffer = 0, read_buffer = 0, pack_buffer = 0;
        std::array<GLint, 4> pack{};
    };

    GLuint framebuffer_name(const SP<Render::IFramebuffer> &image) {
        auto *framebuffer = dynamic_cast<Render::GL::CGLFramebuffer *>(image.get());
        require(framebuffer && framebuffer->getFBID(), "expected a real native GLES framebuffer");
        return framebuffer->getFBID();
    }

    std::vector<std::uint8_t> read_pixels(GLuint framebuffer, unsigned width, unsigned height) {
        const ReadState restore;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        require(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "readback framebuffer incomplete");
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        require(glGetError() == GL_NO_ERROR, "offscreen readback failed");
        return pixels;
    }

    void save_image(const std::filesystem::path &path, std::span<const std::uint8_t> pixels,
        unsigned width, unsigned height) {
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << width << ' ' << height << "\n255\n";
        for (unsigned y = height; y-- > 0;)
            for (unsigned x = 0; x < width; ++x)
                file.write(reinterpret_cast<const char *>(pixels.data() +
                    (static_cast<std::size_t>(y) * width + x) * 4), 3);
        require(bool(file), "cannot write pixel capture");
    }

    void save_result(const Json &result, bool complete = true) {
        const auto directory = std::filesystem::path(output_path);
        const auto name = complete ? "observations.json" : "progress.json";
        const auto temporary = directory / (std::string(name) + ".tmp");
        std::ofstream file(temporary);
        file << result.dump(2) << '\n';
        file.close();
        require(bool(file), "cannot write acceptance report");
        std::filesystem::rename(temporary, directory / name);
    }

    Json timing_json(const swarm_acceptance::TimingStats &stats) {
        return {{"p50", stats.p50}, {"p95", stats.p95}, {"p99", stats.p99}};
    }

    // The source is generated here, never captured from a window or output.
    struct SourceImage {
        SP<Render::IFramebuffer> image;
        GLuint texture = 0;
        SourceImage(Render::CRenderContext &ctx, unsigned width, unsigned height) {
            image = hyprimate::gl::get_work_buffer(ctx, Vector2D{double(width), double(height)});
            require(image && image->getTexture(), "cannot allocate synthetic source");
            require(image->getTexture()->m_size == Vector2D{double(width), double(height)},
                "synthetic source lease has unexpected backing dimensions");
            g_pHyprRenderer->bindFB(ctx, image);
            GLint type = 0, name = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
            require(type == GL_TEXTURE && name > 0, "native source is not texture-backed");
            texture = static_cast<GLuint>(name);
            const auto pixels = synthetic_pixels(width, height);
            const hyprimate::gl::TextureUploadBinding binding;
            const hyprimate::gl::ClientPixelUnpack unpack;
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE,
                pixels.data());
            require(glGetError() == GL_NO_ERROR, "synthetic texture upload failed");
        }
    };

    // Every draw calls the shipped module, including its mesh generation, native
    // layer/filter and final pieces path. No replacement shader or renderer.
    SP<Render::IFramebuffer> draw_native(Render::CRenderContext &ctx, SSwarmStyle &state,
        SSwarmResources &resources, CHyprAnimationCanvas::Resources &canvas_resources,
        const SourceImage &source, unsigned width, unsigned height) {
        CHyprAnimationCanvas canvas(ctx, canvas_resources);
        const Box box{0, 0, double(width), double(height)};
        const hyprimate::animation::Draw<CHyprAnimationCanvas> draw{
            .canvas = &canvas, .image = &source.image, .source = box, .output = box,
            .canvas_box = box, .image_origin = {0, 0}, .image_size = {double(width), double(height)}};
        require(SSwarmModule::draw(state, draw, resources) && canvas.layer(), "native canvas draw failed");
        return canvas.layer();
    }

    s::GlProc resolve(const char *name) {
        return reinterpret_cast<s::GlProc>(eglGetProcAddress(name));
    }

    enum class Scenario { Open, Move, Close, RetainedOpenClose, RetainedMoveClose };
    const char *scenario_name(Scenario scenario) {
        switch (scenario) {
            case Scenario::Open: return "open";
            case Scenario::Move: return "move";
            case Scenario::Close: return "close";
            case Scenario::RetainedOpenClose: return "retained-open-close";
            case Scenario::RetainedMoveClose: return "retained-move-close";
        }
        throw std::runtime_error("unknown scenario");
    }

    Json run_case(Render::CRenderContext &ctx, s::Program &program, const s::Values &values,
        const hyprimate::SwarmParams &parameters, unsigned width, unsigned height,
        Scenario scenario, SSwarmResources &resources,
        CHyprAnimationCanvas::Resources &canvas_resources) {
        const std::string name = std::string(scenario_name(scenario)) + "-" +
            std::to_string(width) + "x" + std::to_string(height);
        SourceImage source(ctx, width, height);
        SP<Render::IFramebuffer> output;
        const s::Source source_view{.texture = source.texture, .width = width, .height = height};
        // Swarm authors no CLIP_PRESENT flag; do not invent an optional receipt clip.
        s::Target target{.width = width, .height = height, .clear_before_render = true};
        s::Instance instance;
        std::string error;
        require(instance.initialize(program, width, height, error), "guest initialize: " + error);
        SSwarmStyle native;
        native.creature = "spider";
        hyprimate::EdgeSet sides;
        for (auto edge : {hyprimate::Edge::Top, hyprimate::Edge::Bottom,
                 hyprimate::Edge::Left, hyprimate::Edge::Right}) sides.add(edge);
        constexpr std::uint32_t edge_sides = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE |
            HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;
        const Box screen{0, 0, 1920, 1080};
        Box capture{300, 210, double(width), double(height)};
        constexpr std::uint64_t close_seed = f::EVENT_SEED ^ 0x55ULL;
        std::uint64_t tick = 0;
        SP<Render::IFramebuffer> native_output;
        std::vector<double> native_times, package_times, project_times, render_times;
        Json comparisons = Json::array();
        bool visual_ok = true;
        bool saw_coverage = false;
        const bool retained_open = scenario == Scenario::RetainedOpenClose;
        const bool retained_move = scenario == Scenario::RetainedMoveClose;

        const auto render = [&](HyprimateWindowObservationV1 wire, bool measured, bool capture_pixels) {
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame frame{};
            frame.tick = wire.tick; frame.seed = f::ACQUISITION_SEED;
            frame.event = wire.event == HYPRIMATE_OPEN ? s::Event::Open :
                wire.event == HYPRIMATE_MOVE ? s::Event::Move : s::Event::Close;
            frame.elapsed = static_cast<float>(wire.event_elapsed_s);
            frame.delta = static_cast<float>(f::FRAME_SECONDS);
            frame.duration = static_cast<float>(f::DURATION_SECONDS);
            frame.width = width; frame.height = height; frame.scale = 1;
            frame.geometry = {float(capture.x), float(capture.y), float(capture.w), float(capture.h)};
            frame.previous_geometry = frame.geometry;
            double native_ms = 0, package_ms = 0, project_ms = 0, render_ms = 0;
            const auto draw_package = [&] {
                const hyprimate::gl::CRawGlBracket<9> bracket{{}};
                output.reset();
                glFinish();
                const auto begin = Clock::now();
                output = hyprimate::gl::get_work_buffer(ctx, Vector2D{double(width), double(height)});
                require(output && output->getTexture(), "cannot allocate package output");
                target.framebuffer = framebuffer_name(output);
                target.texture = output->getTexture()->m_texID;
                const auto project_begin = Clock::now();
                const bool projected = instance.project_window(wire, frame, error);
                const auto render_begin = Clock::now();
                project_ms = std::chrono::duration<double, std::milli>(render_begin - project_begin).count();
                const bool drawn = projected && instance.render_window(source_view, target,
                    s::WindowDrawMode::Owner, wire.tick, error);
                glFinish();
                const auto end = Clock::now();
                package_ms = std::chrono::duration<double, std::milli>(end - begin).count();
                render_ms = std::chrono::duration<double, std::milli>(end - render_begin).count();
                require(projected && drawn, "guest Project/render: " + error);
                const auto *committed = instance.window_pose(s::WindowPoseSelection::Committed);
                require(committed && committed->tick == wire.tick, "actual guest raster did not commit this tick");
                const auto bounds = f::padded_native_bounds(native.swarm);
                const std::array expected{bounds.x, bounds.y, bounds.w, bounds.h};
                for (unsigned i = 0; i < 4; ++i)
                    require(f::close(committed->pose.bounds[i], expected[i], 2.0e-4),
                        "guest/native projected bounds differ at tick " + std::to_string(wire.tick) +
                        " component " + std::to_string(i) + ": guest=" +
                        std::to_string(committed->pose.bounds[i]) + " native=" + std::to_string(expected[i]));
            };
            const auto native_draw = [&] {
                GLint src = 0, dst = 0, src_alpha = 0, dst_alpha = 0;
                glGetIntegerv(GL_BLEND_SRC_RGB, &src);
                glGetIntegerv(GL_BLEND_DST_RGB, &dst);
                glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_alpha);
                glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_alpha);
                require(glIsEnabled(GL_BLEND) && src == GL_ONE && src_alpha == GL_ONE &&
                        dst == GL_ONE_MINUS_SRC_ALPHA && dst_alpha == GL_ONE_MINUS_SRC_ALPHA,
                    "native draw requires the production premultiplied compositor entry state");
                native_output.reset();
                glFinish();
                const auto begin = Clock::now();
                native_output = draw_native(ctx, native, resources, canvas_resources, source, width, height);
                glFinish();
                native_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
            };
            if (wire.tick & 1) { native_draw(); draw_package(); }
            else { draw_package(); native_draw(); }
            require(glGetError() == GL_NO_ERROR, "GL error after paired draw");
            if (measured) {
                native_times.push_back(native_ms); package_times.push_back(package_ms);
                project_times.push_back(project_ms); render_times.push_back(render_ms);
            }
            if (capture_pixels) {
                const auto a = read_pixels(framebuffer_name(native_output), width, height);
                const auto b = read_pixels(target.framebuffer, width, height);
                const auto stats = swarm_acceptance::compare_rgba(a, b);
                const bool pass = swarm_acceptance::perceptual_gate(stats);
                saw_coverage |= stats.covered_native && stats.covered_package;
                visual_ok &= pass;
                comparisons.push_back({{"tick", wire.tick}, {"max", stats.max}, {"mean", stats.mean},
                    {"p99_9", stats.p999}, {"fraction_over_2", stats.over2},
                    {"fraction_over_5", stats.over5}, {"fraction_over_8", stats.over8},
                    {"covered_native", stats.covered_native}, {"covered_package", stats.covered_package},
                    {"pixels", stats.pixels}, {"pass", pass}});
                const auto stem = std::filesystem::path(output_path) / (name + "-t" + std::to_string(wire.tick));
                save_image(stem.string() + "-native.ppm", a, width, height);
                save_image(stem.string() + "-package.ppm", b, width, height);
                std::vector<std::uint8_t> difference(a.size());
                for (std::size_t i = 0; i < a.size(); ++i)
                    difference[i] = static_cast<std::uint8_t>(std::min(255, 16 * std::abs(int(a[i]) - int(b[i]))));
                save_image(stem.string() + "-diff16.ppm", difference, width, height);
            }
        };

        const auto observe = [&](const HyprimateWindowObservationV1 &wire) {
            HyprimateWindowStepResultV1 result{};
            if (!instance.observe_window(wire, values, result, error,
                    wire.event == HYPRIMATE_MOVE ? 0 : edge_sides))
                throw std::runtime_error("guest Observe tick " + std::to_string(wire.tick) + ": " + error);
            require(result.status == HYPRIMATE_WINDOW_DRAW, "native/guest active status mismatch");
            if (result.action == HYPRIMATE_WINDOW_DRIVE)
                for (unsigned i = 0; i < 4; ++i)
                    require(result.body[i] == wire.goal_body[i], "Open DRIVE did not request the supplied goal");
        };
        const auto open_steps = [&](unsigned steps, bool measured) {
            native.swarm.begin(hyprimate::Transition::Open, parameters, f::EVENT_SEED,
                {.capture = capture, .body = capture, .screen = screen}, sides, f::DURATION_SECONDS * 1000);
            for (unsigned step = 1; step <= steps; ++step) {
                auto wire = f::observation(++tick, step * f::FRAME_SECONDS, capture, screen);
                require(native.swarm.advance(f::FRAME_SECONDS), "native Open completed before sample");
                observe(wire);
                if (measured || step == steps)
                    render(wire, measured && step >= 9, measured && (step == 16 || step == 48 || step == 84 || step == 94));
            }
        };
        const auto move_steps = [&](unsigned steps, bool measured) {
            native.swarm.begin_movement(parameters, f::ACQUISITION_SEED,
                {.capture = capture, .body = capture, .screen = screen});
            for (unsigned step = 1; step <= steps; ++step) {
                const Box previous = capture;
                capture.x += (step / 8) % 2 ? -6 : 6;
                capture.y += (step / 11) % 2 ? -3 : 3;
                auto wire = f::move_observation(++tick, capture, &previous, true, screen);
                native.swarm.update_movement({.capture = capture, .body = capture, .screen = screen});
                native.swarm.set_movement_params(parameters);
                require(native.swarm.advance(f::FRAME_SECONDS, true), "native held Move completed");
                observe(wire);
                if (measured || step == steps)
                    render(wire, measured && step >= 9, measured && (step == 16 || step == 48 || step == 80 || step == 94));
            }
        };
        if (scenario == Scenario::Open) open_steps(95, true);
        else if (scenario == Scenario::Move) move_steps(95, true);
        else {
            if (retained_open) open_steps(48, false);
            if (retained_move) move_steps(40, false);
            native.swarm.begin(hyprimate::Transition::Close, parameters, close_seed,
                {.capture = capture, .body = capture, .screen = screen}, sides, f::DURATION_SECONDS * 1000);
            for (unsigned step = 0; step < 96; ++step) {
                auto wire = f::observation(++tick, step * f::FRAME_SECONDS, capture, screen);
                wire.event = HYPRIMATE_CLOSE;
                wire.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                if (retained_open) wire.previous_event = HYPRIMATE_OPEN;
                else if (retained_move) wire.previous_event = HYPRIMATE_MOVE;
                wire.event_seed = close_seed;
                wire.flags = HYPRIMATE_WINDOW_DYING | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
                if (!step) {
                    wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
                    if (retained_open || retained_move) wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
                }
                wire.delta_s = step ? f::FRAME_SECONDS : 0;
                require(native.swarm.advance(wire.delta_s), "native Close completed before sample");
                observe(wire);
                render(wire, step >= 8, step == 0 || step == 24 || step == 48 || step == 80);
            }
        }
        visual_ok &= saw_coverage && !comparisons.empty();
        const auto nat = swarm_acceptance::summarize(native_times);
        const auto pkg = swarm_acceptance::summarize(package_times);
        const bool timing_ok = swarm_acceptance::timing_pass(nat, pkg);
        const auto &stats = instance.statistics();
        std::fprintf(stderr, "swarm-acceptance case=%s samples=%zu native_ms=%.6f/%.6f/%.6f "
            "package_ms=%.6f/%.6f/%.6f visual=%s timing=%s\n", name.c_str(), native_times.size(),
            nat.p50, nat.p95, nat.p99, pkg.p50, pkg.p95, pkg.p99,
            visual_ok ? "PASS" : "FAIL", timing_ok ? "PASS" : "FAIL");
        std::fflush(stderr);
        return {{"name", name}, {"width", width}, {"height", height}, {"count", parameters.count},
            {"samples", native_times.size()}, {"native_ms", timing_json(nat)}, {"package_ms", timing_json(pkg)},
            {"package_project_cpu_ms", timing_json(swarm_acceptance::summarize(project_times))},
            {"package_render_wall_ms", timing_json(swarm_acceptance::summarize(render_times))},
            {"package_resources", {{"allocations", stats.allocations}, {"allocated_bytes", stats.allocated_bytes},
                {"draws", stats.draws}, {"upload_bytes", stats.upload_bytes}, {"copy_bytes", stats.copy_bytes}}},
            {"native_samples_ms", native_times}, {"package_samples_ms", package_times},
            {"comparisons", comparisons}, {"visual_pass", visual_ok}, {"timing_pass", timing_ok},
            {"pass", visual_ok && timing_ok}};
    }

    void run(Render::CRenderContext &ctx) {
        require(eglGetCurrentContext() != EGL_NO_CONTEXT, "no compositor EGL context");
        require(glGetError() == GL_NO_ERROR, "compositor entered probe with a GL error");
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const auto draw_state = ctx.saveDrawState();
        // Native final pieces inherit blending. Normal mapped drawing enters
        // with premultiplied blending (Hyprland drawSurface -> blend(true)).
        // The raw bracket's default ONE/ZERO unblended material baseline is
        // not that caller contract: transparent overlapping pieces overwrite.
        const hyprimate::gl::CRawGlBracket<9> bracket{{
            .blend = true, .blend_src = GL_ONE, .blend_dst = GL_ONE_MINUS_SRC_ALPHA}};
        const std::string version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        const std::string renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (requested_backend == "mesa")
            require(major == 3 && minor == 0 && renderer.find("llvmpipe") != std::string::npos,
                "gate requires actual llvmpipe GLES 3.0");
        else
            require(major == 3 && minor == 2 && renderer.find("NVIDIA") != std::string::npos,
                "gate requires actual NVIDIA GLES 3.2");
        SSharedStyleResources shared;
        SSwarmResources resources(shared);
        CHyprAnimationCanvas::Resources canvas_resources;
        std::string error;
        report = Json{{"gl_version", version}, {"renderer", renderer}, {"backend", requested_backend},
            {"native_path", "shipped SSwarmModule::draw -> draw_canvas -> render_swarm_layer/CSwarmSurface -> native final pieces"},
            {"source", "generated synthetic premultiplied RGBA; no window/output capture"},
            {"scale", 1}, {"clip", "full isolated window-sized canvas, identical on both paths"},
            {"timing_scope", "native mesh generation+layer/filter/final draw; package Project+prefix upload+render/final draw; both include isolated output work-buffer acquisition and glFinish; Observe/model advance and readback/report excluded"},
            {"timing_order", "alternating native/package first by tick"},
            {"native_entry_blend", "enabled; GL_ONE, GL_ONE_MINUS_SRC_ALPHA for RGB and alpha; asserted before every native draw"},
            {"split_timing_scope", "Project CPU includes guest projection and staging; render wall includes prefix upload, rendering and glFinish; splits do not add synchronization"},
            {"pixel_statistic", "per-pixel maximum absolute RGBA byte difference; mean and p99.9 over all pixels"},
            {"thresholds", {{"max_rgba", 8}, {"mean_pixel_max", 0.25}, {"fraction_over_5", 0.001},
                {"native_empty_requires_exact_zero", true}, {"package_p50_extra_ms", 0.10}, {"package_p95_relative_to_native", 1.0}}},
            {"scenarios", Json::array()}, {"complete", false}, {"pass", true}};
        for (const auto &[width, height, count] : std::array{
                 std::array<unsigned, 3>{440, 300, 250}, std::array<unsigned, 3>{1280, 720, 400}}) {
            auto package = s::load_package(package_path);
            require(bool(package), package ? "" : package.error());
            auto defaults = s::parameter_values(*package);
            require(bool(defaults), defaults ? "" : defaults.error());
            auto parameters = f::matched_default_parameters(*package, *defaults);
            parameters.count = static_cast<int>(count);
            (*defaults)[f::parameter_index(*package, "count")].integer = count;
            s::Program program;
            require(program.initialize_window(std::move(*package), *defaults, error, resolve), "program prepare: " + error);
            for (auto scenario : {Scenario::Open, Scenario::Move, Scenario::Close,
                     Scenario::RetainedOpenClose, Scenario::RetainedMoveClose}) {
                try {
                    auto result = run_case(ctx, program, *defaults, parameters, width, height,
                        scenario, resources, canvas_resources);
                    report["pass"] = report["pass"].get<bool>() && result["pass"].get<bool>();
                    report["scenarios"].push_back(std::move(result));
                } catch (const std::exception &error) {
                    report["pass"] = false;
                    report["scenarios"].push_back({{"name", scenario_name(scenario)}, {"width", width},
                        {"height", height}, {"count", count}, {"pass", false}, {"error", error.what()}});
                    const auto gl_error = glGetError();
                    if (gl_error != GL_NO_ERROR)
                        throw std::runtime_error("GL error after failed case: " + std::to_string(gl_error));
                }
                save_result(report, false);
            }
        }
        report["complete"] = true;
        save_result(report);
    }

    class NativePass final : public IPassElement {
      public:
        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            try { run(ctx); }
            catch (const std::exception &error) {
                report["pass"] = false;
                report["complete"] = false;
                report["error"] = error.what();
                try { save_result(report); }
                catch (const std::exception &io_error) {
                    std::fprintf(stderr, "swarm-native-probe report-error=\"%s\"\n", io_error.what());
                }
                std::fprintf(stderr, "swarm-native-probe status=error reason=\"%s\"\n", error.what());
            }
            return {};
        }
        bool needsLiveBlur(Render::CRenderContext &) override { return false; }
        bool needsPrecomputeBlur(Render::CRenderContext &) override { return false; }
        bool undiscardable(Render::CRenderContext &) override { return true; }
        bool disableSimplification(Render::CRenderContext &) override { return true; }
        const char *passName() override { return PASS_NAME; }
        ePassElementType type() override { return EK_CUSTOM; }
    };
}

    int arm(lua_State *L) {
        const char *package = luaL_checkstring(L, 1);
        const char *output = luaL_checkstring(L, 2);
        const char *backend = luaL_checkstring(L, 3);
        if (armed) return luaL_error(L, "probe is already armed");
        if (std::string_view(backend) != "nvidia" && std::string_view(backend) != "mesa")
            return luaL_error(L, "backend must be nvidia or mesa");
        package_path = package; output_path = output; requested_backend = backend;
        std::filesystem::create_directories(output_path);
        if (std::filesystem::exists(std::filesystem::path(output_path) / "observations.json"))
            return luaL_error(L, "acceptance output already exists");
        armed = true;
        lua_pushboolean(L, true);
        return 1;
    }

APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }
APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::string(__hyprland_api_get_hash()) != std::string(__hyprland_api_get_client_hash()))
        throw std::runtime_error("Hyprland/header version mismatch");
    const char *enabled = std::getenv("HYPRIMATE_SWARM_ACCEPTANCE_PROBE");
    if (!enabled || std::string_view(enabled) != "1")
        throw std::runtime_error("private acceptance probe is not enabled");
    if (!HyprlandAPI::addLuaFunction(handle, "swarm_acceptance", "run", &arm))
        throw std::runtime_error("cannot register acceptance Lua function");
    stage = Event::bus()->m_events.render.stage.listen([](const Event::SRenderStageEvent &event) {
        if (armed && event.stage == RENDER_POST_WINDOWS && event.context &&
            event.context->get().m_mode == Render::RENDER_MODE_NORMAL) {
            armed = false;
            Render::IHyprRenderer::addPassElement(event.context->get(), makeUnique<NativePass>());
        }
    });
    return {PASS_NAME, "private synthetic native Swarm canvas probe", "Hyprimate test", "1"};
}
APICALL EXPORT void PLUGIN_EXIT() {
    stage.reset();
    if (g_pHyprRenderer) {
        auto &ctx = g_pHyprRenderer->context();
        auto &current = Render::IHyprRenderer::currentPass(ctx);
        current.removeAllOfType(PASS_NAME);
        if (&current != &ctx.m_pass) ctx.m_pass.removeAllOfType(PASS_NAME);
    }
}

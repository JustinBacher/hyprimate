#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "window/liquid/LiquidLifecycle.hpp"

using namespace hyprimate;
namespace s = hyprimate::shader;

static void require(bool condition, std::string error) {
    if (!condition) throw std::runtime_error(error);
}
static void put(double (&wire)[4], Box box) {
    wire[0] = box.x; wire[1] = box.y; wire[2] = box.w; wire[3] = box.h;
}
static void compare(const double (&wire)[4], Box box, const char *what) {
    const std::array expected{box.x, box.y, box.w, box.h};
    for (unsigned i = 0; i < 4; ++i)
        if (!std::isfinite(wire[i]) || !std::isfinite(expected[i]) || std::abs(expected[i] - wire[i]) > 1e-5)
            throw std::runtime_error(std::string(what) + " component " + std::to_string(i) + ": " +
                std::to_string(expected[i]) + " vs " + std::to_string(wire[i]));
}

int main(int argc, char **argv) try {
    const bool require_es30 = argc == 3 && std::string_view(argv[2]) == "--require-es30";
    if ((argc != 2 && !require_es30) || (argc == 3 && !require_es30)) {
        std::fprintf(stderr, "usage: %s <staged-effect.json> [--require-es30]\n", argv[0]);
        return 2;
    }
    gl_harness::CContext ctx(96, 64);
    if (!ctx.valid()) {
        std::fprintf(stderr, "SKIP: no GLES context\n");
        return 77;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (require_es30 && (major != 3 || minor != 0)) {
        std::fprintf(stderr, "SKIP: test requires an actual GLES 3.0 context\n");
        return 77;
    }
    std::fprintf(stderr, "%s | %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    auto package = s::load_package(argv[1]);
    if (!package) throw std::runtime_error(package.error());
    auto defaults = s::parameter_values(*package);
    if (!defaults) throw std::runtime_error(defaults.error());
    auto retimed = s::parameter_values(*package, "{\"natural_timing\":false}");
    if (!retimed) throw std::runtime_error(retimed.error());
    s::Program program;
    std::string error;
    require(program.initialize_window(std::move(*package), *defaults, error, eglGetProcAddress), error);
    GLuint textures[2]{}, fbo = 0;
    glGenTextures(2, textures);
    for (auto texture : textures) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 96, 64);
    }
    std::array<unsigned char, 96 * 64 * 4> image;
    for (std::size_t pixel = 0; pixel < image.size(); pixel += 4) {
        image[pixel] = 226; image[pixel + 1] = 118; image[pixel + 2] = 29; image[pixel + 3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    const s::Source source{textures[0], 96, 64};
    s::Target target{fbo, textures[1], 96, 64};
    constexpr Box goal{300, 210, 440, 300}, screen{0, 0, 1280, 960};
    constexpr double elapsed = 1.0 / 60, duration = 0.88;
    constexpr std::uint64_t seed = 0xc0a5e6d468985fc3ULL;
    constexpr LiquidParams movement{.viscosity = .75F, .elasticity = .5F, .momentum = .5F, .variation = .5F};
    const auto edge = resolve_edge_frame(goal, goal, screen, {}, Edge::Bottom, true);
    require(edge.has_value(), "native edge");
    for (unsigned trial = 0; trial < 4; ++trial) {
        const bool retime = trial == 1;
        const bool interrupt = trial == 2;
        const bool move = trial == 3;
        s::Instance runtime;
        require(runtime.initialize(program, 440, 300, error), error);
        runtime.profile_wasm(true);
        LiquidLifecycle native{movement, seed};
        const TransitionParams tuning{.duration_ms = retime ? duration * 1000.0 : -1.0};
        if (!move) require(native.begin_open(*edge, tuning, .65F), "open native fixture");
        Box body = goal;
        unsigned phase_frames = 0;
        unsigned ever_ink = 0;
        unsigned finished = 0;
        auto event = move ? s::Event::Move : s::Event::Open;
        double time = 0;
        for (unsigned tick = 1; tick < 300; ++tick) {
            const bool close_now = interrupt && tick == 19;
            if (close_now) {
                require(native.begin_close(body, goal, edge, tuning, .65F, true) == LiquidClose::Owned,
                    "close native fixture");
                event = s::Event::Close;
                time = 0;
            }
            const Box previous = body;
            const bool translation = (move && tick <= 12) || (interrupt && tick == 8);
            if (translation) { body.x += (tick & 1) ? 10 : 17; body.y -= 6; }
            HyprimateWindowObservationV1 wire{};
            wire.tick = tick;
            wire.acquisition_seed = seed;
            wire.event_seed = seed + (event == s::Event::Close ? 2 : 1);
            wire.event = static_cast<std::uint32_t>(event);
            wire.previous_event = event == s::Event::Close ? static_cast<std::uint32_t>(HYPRIMATE_OPEN) :
                HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            wire.phase = HYPRIMATE_WINDOW_OBSERVE;
            wire.flags = HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
                HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
            if (tick == 1 || close_now) wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
            if (close_now) wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            if (event == s::Event::Close) wire.flags |= HYPRIMATE_WINDOW_DYING;
            wire.delta_s = tick == 1 || close_now ? 0 : elapsed;
            time += wire.delta_s;
            wire.event_elapsed_s = time;
            wire.requested_duration_s = duration;
            wire.scale = 1;
            put(wire.body, body); put(wire.capture, body); put(wire.goal_body, goal);
            put(wire.rest_capture, goal); put(wire.screen, screen); put(wire.work_area, screen);
            if (!move) {
                wire.edge = HYPRIMATE_WINDOW_EDGE_BOTTOM;
                wire.edge_frame[0] = edge->edge_distance; wire.edge_frame[1] = edge->capture_far;
                wire.edge_frame[2] = edge->body_near; wire.edge_frame[3] = edge->body_far;
                wire.edge_frame[4] = edge->body_t0; wire.edge_frame[5] = edge->body_t1;
            }
            std::optional<LiquidTranslation> input;
            if (translation) {
                input.emplace(previous, body);
                wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
                put(wire.motion_from_body, previous); put(wire.motion_from_capture, previous);
                put(wire.motion_body, body); put(wire.motion_capture, body);
                wire.sample_s = elapsed;
            }
            const auto expected = native.advance({wire.delta_s, body, body, goal, input, true, true},
                movement, {.65F}, {.5F});
            HyprimateWindowStepResultV1 result{};
            const bool observed = runtime.observe_window(wire, retime ? *retimed : *defaults, result, error);
            require(observed, "observe " + std::to_string(tick) + ": " + error);
            require(result.status == (expected.running ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
                "terminal stage differs at " + std::to_string(tick));
            require(result.action == (expected.placement == LiquidPlacement::Drive ? HYPRIMATE_WINDOW_DRIVE :
                expected.placement == LiquidPlacement::Release ? HYPRIMATE_WINDOW_RELEASE : HYPRIMATE_WINDOW_ACTION_NONE),
                "body action differs at " + std::to_string(tick));
            if (result.action == HYPRIMATE_WINDOW_DRIVE) { compare(result.body, expected.body, "body"); body = expected.body; }
            else if (result.action == HYPRIMATE_WINDOW_RELEASE) body = goal;
            if (!expected.running) { finished = tick; break; }
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            put(wire.body, body); put(wire.capture, body);
            const s::Frame frame{.tick = tick, .seed = seed, .event = event, .elapsed = static_cast<float>(time),
                .duration = static_cast<float>(duration), .width = static_cast<float>(body.w),
                .height = static_cast<float>(body.h)};
            const bool projected = runtime.project_window(wire, frame, error);
            require(projected, "project " + std::to_string(tick) + ": " + error);
            const Box local{0, 0, body.w, body.h};
            const auto pose = native.fit_pose({body.w, body.h});
            Box bounds = liquid_render_extents(pose, local, native.grid);
            expand_box(bounds, native.dying ? 16.0 : 4.0);
            if (auto visible = liquid_visible_box(pose, local)) bounds = intersect_boxes(bounds, *visible);
            const auto *staged = runtime.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->tick == tick, "staged receipt");
            compare(staged->pose.bounds, bounds, "Liquid pose bounds");
            target.domain = {static_cast<float>(bounds.x / body.w), static_cast<float>(bounds.y / body.h),
                static_cast<float>(bounds.w / body.w), static_cast<float>(bounds.h / body.h)};
            target.private_clip = (staged->pose.flags & HYPRIMATE_WINDOW_CLIP_PRESENT)
                ? std::optional{s::Clip{0, 0, 96, 64}} : std::nullopt;
            const auto before_wasm = runtime.wasm_statistics();
            const bool drawn = runtime.render_window(source, target, s::WindowDrawMode::Owner, tick, error);
            require(drawn, "render " + std::to_string(tick) + ": " + error);
            const auto committed_render = runtime.statistics();
            const auto committed_wasm = runtime.wasm_statistics();
            const auto *committed = runtime.window_pose(s::WindowPoseSelection::Committed);
            require(committed && committed->tick == tick, "render did not commit staged pose");
            const bool replayed = runtime.render_window(source, target, s::WindowDrawMode::Owner, tick, error);
            require(replayed, "repeat render " + std::to_string(tick) + ": " + error);
            require(runtime.statistics().upload_bytes == committed_render.upload_bytes,
                "repeat render uploaded staged state again");
            require(runtime.wasm_statistics().host_calls == committed_wasm.host_calls &&
                committed_wasm.host_calls >= before_wasm.host_calls,
                "repeat render replayed guest host calls");
            ++phase_frames;
            if (tick % 5 == 0) {
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                std::array<unsigned char, 4> rgba{};
                glReadPixels(48, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                ever_ink += rgba[0] > 100 && rgba[1] > 40 && rgba[2] > 5 &&
                    rgba[0] > rgba[1] && rgba[1] > rgba[2] && rgba[3] > 100;
            }
        }
        require(phase_frames > 10 && ever_ink && finished, "Liquid did not visibly finish");
        const auto wasm = runtime.wasm_statistics();
        std::printf("mode=%u projected=%u terminal=%u visible_center_samples=%u host_calls=%llu upload_bytes=%llu\n",
            trial, phase_frames, finished, ever_ink, static_cast<unsigned long long>(wasm.host_calls),
            static_cast<unsigned long long>(runtime.statistics().upload_bytes));
    }
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(2, textures);
    require(glGetError() == GL_NO_ERROR, "GLES error after replay");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Liquid package replay: %s\n", error.what());
    return 1;
}

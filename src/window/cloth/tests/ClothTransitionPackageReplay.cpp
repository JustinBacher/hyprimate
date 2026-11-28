// Seeded native/package pose, material and asymmetric-source RGBA replay through the
// actual worker mailbox, owner receipt and package GLES renderer.
#define main cloth_move_replay_main
#include "ClothPackageReplay.cpp"
#undef main

#include <optional>

namespace {
constexpr double SLICE = 1.0 / 240.0;
constexpr unsigned LIMIT = 700;

struct ProgramFixture {
    s::Program program;
    s::Values values;
    explicit ProgramFixture(const char *manifest) {
        auto package = s::load_package(manifest);
        require(bool(package), package ? "" : package.error());
        auto parsed = s::parameter_values(*package);
        require(bool(parsed), parsed ? "" : parsed.error());
        values = *parsed;
        std::string error;
        const bool ready = program.initialize_window(std::move(*package), values, error, eglGetProcAddress);
        require(ready, "program initialize: " + error);
    }
};

struct TickReference {
    ClothFlutter native;
    Box capture{};
};
struct TrackResult {
    ClothFlutter native;
    Box capture{};
    std::vector<std::uint8_t> pixels;
    unsigned draws = 0;
};

HyprimateWindowObservationV1 wire_for(std::uint64_t tick, s::Event event, Box capture, Box previous,
    double delta, bool first, bool motion, bool from_open) {
    auto wire = observation(tick, capture, previous, motion);
    wire.event = event == s::Event::Open ? HYPRIMATE_OPEN : event == s::Event::Close ? HYPRIMATE_CLOSE :
        event == s::Event::Resize ? HYPRIMATE_RESIZE : HYPRIMATE_MOVE;
    wire.previous_event = from_open ? HYPRIMATE_OPEN : HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
    wire.flags = HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | (first ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0);
    if (event == s::Event::Open) wire.flags |= HYPRIMATE_WINDOW_OPEN_ENABLED;
    if (event == s::Event::Close) wire.flags |= HYPRIMATE_WINDOW_DYING;
    if (event == s::Event::Move || event == s::Event::Resize)
        wire.flags |= HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
            (event == s::Event::Resize ? HYPRIMATE_WINDOW_RESIZE_HELD : HYPRIMATE_WINDOW_MOVE_HELD);
    if (event == s::Event::Resize && motion) wire.motion_flags |= HYPRIMATE_WINDOW_RESIZED;
    if (event == s::Event::Open || event == s::Event::Close) {
        wire.edge = HYPRIMATE_WINDOW_EDGE_BOTTOM;
        wire.edge_frame[0] = 1;
    }
    wire.delta_s = delta;
    wire.event_elapsed_s = tick * delta;
    wire.requested_duration_s = 1.4;
    return wire;
}

// Open and Close bounds are pixels; normalized motion bounds are capture-relative.
std::array<double, 4> normalized_bounds(const HyprimateWindowPoseResultV1 &pose,
    s::Event event, Box capture) {
    if (event == s::Event::Move || event == s::Event::Resize)
        return {pose.bounds[0], pose.bounds[1], pose.bounds[2], pose.bounds[3]};
    return {(pose.bounds[0] + 4) / capture.w - .5, (pose.bounds[1] + 4) / capture.h - .5,
        (pose.bounds[2] - 8) / capture.w, (pose.bounds[3] - 8) / capture.h};
}

TrackResult drive(s::Instance &instance, const s::Values &values, hyprimate::wasm::WindowWorkerPool &pool,
    Targets &targets, NativeSheetRenderer &renderer, ClothFlutter &native, s::Event event,
    Box start, std::uint64_t &tick, unsigned stop_after_draws, bool from_open,
    const std::vector<std::uint8_t> *expected_first = nullptr) {
    const bool motion = event == s::Event::Move || event == s::Event::Resize;
    ClothMovementParams material{.strength = static_cast<double>(.65F), .flutter = .5,
        .shading = static_cast<double>(.7F), .variation = .5};
    std::vector<TickReference> references;
    references.resize(static_cast<std::size_t>(tick + LIMIT + 1));
    std::vector<std::uint8_t> actual(RGBA_BYTES), expected(RGBA_BYTES);
    TrackResult result;
    result.capture = start;
    Errors geometry_errors;
    RenderErrors pixel_errors;
    bool drawn = false, complete = false;
    for (unsigned iteration = 0; iteration < LIMIT; ++iteration) {
        const bool first = iteration == 0;
        const Box previous = result.capture;
        if (motion) {
            result.capture.x += 3;
            result.capture.y += 1;
            if (event == s::Event::Resize) {
                result.capture.w += 1;
                result.capture.h += .5;
            }
            if (first) native.begin_movement(material, SEED, previous);
            native.update_movement(result.capture, SLICE);
            native.advance(SLICE);
            require(native.wait_for_snapshots(static_cast<int>(iteration / 2 + 2), 10), "motion snapshot timeout");
        } else if (drawn) {
            native.advance(SLICE);
        }
        const double delta = motion || drawn ? SLICE : 0;
        ++tick;
        references[static_cast<std::size_t>(tick)] = {native, result.capture};
        auto input = wire_for(tick, event, result.capture, previous, delta, first, motion, from_open);
        HyprimateWindowStepResultV1 step{};
        std::string error;
        require(instance.observe_window(input, values, step, error), "observe: " + error);
        input.phase = HYPRIMATE_WINDOW_PROJECT;
        input.delta_s = 0;
        s::Frame frame{};
        frame.tick = tick;
        frame.seed = SEED;
        frame.event = event;
        frame.width = static_cast<float>(result.capture.w);
        frame.height = static_cast<float>(result.capture.h);
        frame.scale = 1;
        frame.duration = 1.4F;
        const auto status = instance.project_worker_window(input, frame, error);
        require(status != s::WindowProjectStatus::Error, "project: " + error);
        if (status == s::WindowProjectStatus::Complete) { complete = true; break; }
        require(instance.authorize_worker_window(tick, pool, error), "authorize: " + error);
        if (status == s::WindowProjectStatus::Staged) {
            const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->frame.tick < references.size(), "invalid receipt provenance");
            const auto &reference = references[static_cast<std::size_t>(staged->frame.tick)];
            SheetFrame native_frame;
            const auto expected_pose = native_pose(reference.native, material, native_frame,
                result.capture.w, result.capture.h);
            const auto bounds = normalized_bounds(staged->pose, event, result.capture);
            probe::uploads.clear();
            probe::capture = true;
            const bool ok = instance.render_window(targets.src(), targets.dst(), s::WindowDrawMode::Owner, tick, error);
            probe::capture = false;
            require(ok, "owner draw: " + error);
            compare_pose(expected_pose, bounds, tick, geometry_errors);
            read_rgba(targets.framebuffer, actual);
            renderer.render(native_frame, expected_pose.alpha, expected_pose.lit != 0, targets);
            read_rgba(targets.native_output_framebuffer, expected);
            compare_rgba(expected, actual, tick, true, pixel_errors);
            if (!drawn && expected_first) require(actual == *expected_first, "first Close is not the drawn predecessor");
            result.native = reference.native;
            result.pixels = actual;
            ++result.draws;
            drawn = true;
            if (stop_after_draws && result.draws >= stop_after_draws) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    require(result.draws > 0, "worker produced no owner draws");
    if (!stop_after_draws) require(complete, "worker did not complete");
    std::printf("event=%u poses=%u max-position=%.3g shade-steps=%d bounds=%.3g alpha=%.3g rgba=%d edge=%zu complete=%d\n",
        static_cast<unsigned>(event), result.draws, static_cast<double>(geometry_errors.position),
        geometry_errors.shade_steps, geometry_errors.bounds, static_cast<double>(geometry_errors.alpha),
        pixel_errors.max_channel_error, pixel_errors.max_edge_pixels, complete);
    return result;
}

void run_case(const char *transition_manifest, const char *motion_manifest, s::Event predecessor,
    bool interrupt) {
    ProgramFixture transition(transition_manifest);
    std::optional<ProgramFixture> motion;
    if (predecessor == s::Event::Move || predecessor == s::Event::Resize) motion.emplace(motion_manifest);
    s::Instance instance;
    std::string error;
    require(instance.initialize(motion ? motion->program : transition.program, WIDTH, HEIGHT, error), "instance: " + error);
    const std::array<Box, 2> open_obstacles{{
        {REST.x - 20, REST.y, 16, REST.h},
        {REST.x + REST.w + 4, REST.y + 10, 18, REST.h / 2},
    }};
    const std::array<Box, 2> close_obstacles{{
        {REST.x - 14, REST.y + 12, 10, REST.h},
        {REST.x, REST.y + REST.h + 8, REST.w, 20},
    }};
    const auto wire_obstacles = [](const auto &boxes) {
        HyprimateWindowWorkerObstaclesV3 wire{};
        wire.count = static_cast<std::uint32_t>(boxes.size());
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            wire.boxes[i][0] = boxes[i].x;
            wire.boxes[i][1] = boxes[i].y;
            wire.boxes[i][2] = boxes[i].w;
            wire.boxes[i][3] = boxes[i].h;
        }
        return wire;
    };
    if (!motion) require(instance.set_window_obstacles(wire_obstacles(open_obstacles)), "Open obstacles");
    auto pool = s::make_window_worker_pool();
    require(bool(pool), "worker pool");
    Targets targets;
    NativeSheetRenderer renderer;
    ClothPhysics physics;
    ClothFlutter native;
    ClothParams params{.duration = 1.4, .flutter = .5, .shading = static_cast<double>(.7F)};
    std::uint64_t tick = 0;
    Box capture = REST;
    std::vector<std::uint8_t> predecessor_pixels;
    if (predecessor == s::Event::Open) {
        native.begin(Transition::Open, params, SEED ^ 0xabcdef1234567890ULL, capture, open_obstacles);
        require(native.wait_for_recording(), "native Open recording");
        auto opened = drive(instance, transition.values, *pool, targets, renderer, native,
            s::Event::Open, capture, tick, interrupt ? 24 : 0, false);
        if (!interrupt) return;
        native = opened.native;
        capture = opened.capture;
        predecessor_pixels = std::move(opened.pixels);
        require(instance.suspend_window_worker_for_close(), "suspend Open");
    } else if (motion) {
        auto moved = drive(instance, motion->values, *pool, targets, renderer, native,
            predecessor, capture, tick, 24, false);
        native = moved.native;
        capture = moved.capture;
        predecessor_pixels = std::move(moved.pixels);
        auto checkpoint = instance.take_window_handoff();
        require(checkpoint.bytes.size() == 78008 && checkpoint.serial != 0, "drawn motion checkpoint missing");
        instance.revoke_window_worker();
        s::Instance close_instance;
        require(close_instance.initialize(transition.program, WIDTH, HEIGHT, error), "close instance: " + error);
        require(close_instance.set_window_obstacles(wire_obstacles(close_obstacles)), "Close obstacles");
        require(close_instance.set_window_handoff(checkpoint.bytes, checkpoint.serial), "Close handoff");
        native.begin(Transition::Close, params, SEED ^ 0xabcdef1234567890ULL, capture, close_obstacles,
            ClothCloseGeometry{Edge::Bottom, SCREEN});
        require(native.wait_for_recording(), "native interrupted Close recording");
        std::uint64_t close_tick = 0;
        drive(close_instance, transition.values, *pool, targets, renderer, native, s::Event::Close,
            capture, close_tick, 0, false, &predecessor_pixels);
        return;
    }
    require(instance.set_window_obstacles(wire_obstacles(close_obstacles)), "Close obstacle snapshot");
    native.begin(Transition::Close, params, SEED ^ 0xabcdef1234567890ULL, capture, close_obstacles,
        ClothCloseGeometry{Edge::Bottom, SCREEN});
    require(native.wait_for_recording(), "native Close recording");
    drive(instance, transition.values, *pool, targets, renderer, native, s::Event::Close,
        capture, tick, 0, predecessor == s::Event::Open, interrupt ? &predecessor_pixels : nullptr);
}
}

int main(int argc, char **argv) try {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: %s transition.json move.json resize.json [--require-es30]\n", argv[0]);
        return 2;
    }
    gl_harness::CContext context(WIDTH, HEIGHT);
    require(context.valid(), "no GLES context");
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (argc == 5) require(std::string_view(argv[4]) == "--require-es30" && major == 3 && minor == 0,
        "requires actual GLES 3.0");
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    run_case(argv[1], argv[2], s::Event::Open, false);
    run_case(argv[1], argv[2], s::Event::Close, false);
    run_case(argv[1], argv[2], s::Event::Open, true);
    run_case(argv[1], argv[2], s::Event::Move, true);
    run_case(argv[1], argv[3], s::Event::Resize, true);
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Cloth transition replay: %s\n", error.what());
    return 1;
}

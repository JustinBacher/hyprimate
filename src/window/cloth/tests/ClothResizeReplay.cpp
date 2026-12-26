// Compare the Resize replay against the independent native sheet renderer.
#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

#include "ClothReplayFixture.inc"

namespace {
    // Allow a small number of edge-owned samples for raster fixed-point variation.
    constexpr int RGBA_CHANNEL_TOLERANCE = 2;
    constexpr std::size_t EDGE_COVERAGE_TOLERANCE = 8;

    struct RenderErrors {
        int max_channel_error = 0;
        std::size_t max_edge_pixels = 0;
        unsigned visible_frames = 0;
    };

    void compare_rgba(const std::vector<std::uint8_t> &native,
        const std::vector<std::uint8_t> &package,
        std::uint64_t tick,
        bool shaded,
        RenderErrors &errors) {
        require(native.size() == RGBA_BYTES && package.size() == RGBA_BYTES,
            "RGBA capture has the wrong size");
        const std::string where =
            "tick " + std::to_string(tick) + (shaded ? " shaded" : " unshaded");
        std::size_t edge_pixels = 0;
        std::size_t native_only = 0, package_only = 0, first_edge = 0;
        bool native_visible = false;
        for (std::size_t pixel = 0; pixel < RGBA_BYTES / 4; ++pixel) {
            const std::size_t offset = pixel * 4;
            native_visible = native_visible || native[offset + 3] != 0;
            // At a fading edge, 0 versus 1 or 2 alpha units is a channel-rounding
            // difference, not evidence that a triangle is geometrically missing.
            // Keep the existing channel tolerance for those samples and the
            // existing coverage tolerance for perceptible coverage differences.
            if ((native[offset + 3] == 0) != (package[offset + 3] == 0) &&
                std::max(native[offset + 3], package[offset + 3]) > RGBA_CHANNEL_TOLERANCE) {
                if (!edge_pixels) first_edge = pixel;
                if (native[offset + 3])
                    ++native_only;
                else
                    ++package_only;
                ++edge_pixels;
                continue;
            }
            for (std::size_t channel = 0; channel < 4; ++channel) {
                const int difference = std::abs(static_cast<int>(native[offset + channel]) -
                                                static_cast<int>(package[offset + channel]));
                errors.max_channel_error = std::max(errors.max_channel_error, difference);
                require(difference <= RGBA_CHANNEL_TOLERANCE,
                    where + " RGBA mismatch at pixel (" + std::to_string(pixel % WIDTH) + "," +
                        std::to_string(pixel / WIDTH) + ") channel " + std::to_string(channel) +
                        ": package=" + std::to_string(package[offset + channel]) +
                        " native=" + std::to_string(native[offset + channel]));
            }
        }
        if (native_visible) ++errors.visible_frames;
        errors.max_edge_pixels = std::max(errors.max_edge_pixels, edge_pixels);
        require(edge_pixels <= EDGE_COVERAGE_TOLERANCE,
            where + " coverage-edge mismatch: " + std::to_string(edge_pixels) +
                " pixels (native-only=" + std::to_string(native_only) +
                ", package-only=" + std::to_string(package_only) + ", first pixel=(" +
                std::to_string(first_edge % WIDTH) + "," + std::to_string(first_edge / WIDTH) +
                "), alpha native=" + std::to_string(native[first_edge * 4 + 3]) +
                ", package=" + std::to_string(package[first_edge * 4 + 3]) + ")");
    }

    void resize_replay(const char *manifest, bool es30, float shading, float shine) {
        const gl_harness::CContext context(WIDTH, HEIGHT);
        require(context.valid(), "no GLES context");
        GLint major{}, minor{};
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (es30 && (major != 3 || minor != 0))
            throw std::runtime_error("requires actual GLES 3.0");
        auto loaded = s::load_package(manifest);
        require(bool(loaded), loaded ? "" : loaded.error());
        auto defaults = s::parameter_values(*loaded);
        require(bool(defaults), defaults ? "" : defaults.error());
        for (std::size_t i = 0; i < loaded->parameters.size(); ++i) {
            if (loaded->parameters[i].name == "shading") (*defaults)[i].numbers[0] = shading;
            if (loaded->parameters[i].name == "shine") (*defaults)[i].numbers[0] = shine;
        }
        const auto value = [&](std::string_view name) {
            const auto it = std::ranges::find(loaded->parameters, name, &s::Parameter::name);
            require(it != loaded->parameters.end(), "missing parameter");
            return (*defaults)[static_cast<std::size_t>(it - loaded->parameters.begin())]
                .numbers[0];
        };
        const ClothMovementParams params{.strength = value("strength"),
            .flutter = value("flutter"),
            .shading = shading,
            .variation = value("variation"),
            .shine = shine,
            .springiness = value("springiness"),
            .gravity = value("gravity")};
        s::Program program;
        std::string error;
        require(program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress),
            "program: " + error);
        s::Instance instance;
        require(instance.initialize(program, WIDTH, HEIGHT, error), "instance: " + error);
        const Targets targets;
        NativeSheetRenderer native_renderer;
        const auto pool = s::make_window_worker_pool();
        const ClothPhysics physics;
        ClothFlutter native;
        Box capture = REST;
        constexpr unsigned ticks = 24;
        std::vector<std::array<SheetFrame, 2>> reference(ticks + 1);
        std::vector<float> opacity(ticks + 1);
        std::vector<std::uint8_t> expected(RGBA_BYTES), actual(RGBA_BYTES);
        RenderErrors errors;
        unsigned compared = 0;
        std::uint64_t last_provenance = 0;
        unsigned last_aspect = 0;
        bool changed_extent_same_serial = false;
        for (unsigned tick = 1; tick <= ticks; ++tick) {
            const Box previous = capture;
            capture.x += tick < 12 ? -4.25 : 4.25;
            capture.y += tick < 12 ? -2.125 : 2.125;
            const unsigned aspect = tick % 2;
            capture.w = aspect ? 640 : 620.375;
            capture.h = aspect ? 360 : 380.625;
            if (tick == 1) native.begin_movement(params, SEED, previous);
            native.update_movement(capture, DT);
            native.advance(DT);
            require(native.wait_for_snapshots(static_cast<int>(2 * tick + 2), 10),
                "native snapshot timeout at tick " + std::to_string(tick));
            native.frame({620.375, 380.625}, reference[tick][0]);
            native.frame({640, 360}, reference[tick][1]);
            opacity[tick] = static_cast<float>(native.opacity());
            auto wire = observation(tick, capture, previous, true);
            wire.scale = 1;  // normalized v3 workers are scale-1 only
            wire.event = HyprimateResize;
            wire.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                            : static_cast<std::uint32_t>(HyprimateResize);
            wire.flags &= ~HyprimateWindowMoveHeld;
            wire.flags |= HyprimateWindowResizeHeld;
            wire.motion_flags |= HyprimateWindowResized;
            HyprimateWindowStepResultV1 result{};
            require(instance.observe_window(wire, *defaults, result, error), "observe: " + error);
            wire.phase = HyprimateWindowProject;
            wire.delta_s = 0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = SEED;
            frame.event = s::Event::Resize;
            frame.width = static_cast<float>(capture.w);
            frame.height = static_cast<float>(capture.h);
            frame.scale = 1;
            const auto status = instance.project_worker_window(wire, frame, error);
            require(status != s::WindowProjectStatus::Error, "project: " + error);
            require(instance.authorize_worker_window(tick, *pool, error), "authorize: " + error);
            if (status == s::WindowProjectStatus::Staged ||
                status == s::WindowProjectStatus::Committed) {
                auto *pose = instance.window_pose(status == s::WindowProjectStatus::Staged
                                                      ? s::WindowPoseSelection::Staged
                                                      : s::WindowPoseSelection::Committed);
                require(pose && pose->frame.tick <= tick && pose->frame.tick > 0,
                    "missing pose provenance");
                const auto provenance = pose->frame.tick;
                changed_extent_same_serial |=
                    provenance == last_provenance && aspect != last_aspect;
                last_provenance = provenance;
                last_aspect = aspect;
                probe::uploads.clear();
                probe::capture = true;
                const bool drawn = instance.render_window(
                    targets.src(), targets.dst(), s::WindowDrawMode::Owner, tick, error);
                probe::capture = false;
                require(drawn, "draw: " + error);
                // Before the CPU reference comparison, project a different authorized
                // extent while the freshly offered quantum is still in flight.
                if (compared >= 5 && !changed_extent_same_serial) {
                    auto next = wire;
                    next.tick = tick + 1;
                    next.phase = HyprimateWindowObserve;
                    next.delta_s = 0;
                    next.motion_flags = 0;
                    for (auto *box : {next.motion_from_body,
                             next.motion_from_capture,
                             next.motion_body,
                             next.motion_capture})
                        std::fill(box, box + 4, 0.0);
                    const unsigned other = 1 - aspect;
                    next.capture[2] = next.body[2] = other ? 640 : 620.375;
                    next.capture[3] = next.body[3] = other ? 360 : 380.625;
                    HyprimateWindowStepResultV1 next_step{};
                    require(instance.observe_window(next, *defaults, next_step, error),
                        "second observe: " + error);
                    next.phase = HyprimateWindowProject;
                    auto next_frame = frame;
                    next_frame.tick = next.tick;
                    next_frame.width = static_cast<float>(next.capture[2]);
                    next_frame.height = static_cast<float>(next.capture[3]);
                    const auto nextStatus = instance.project_worker_window(next, next_frame, error);
                    require(nextStatus == s::WindowProjectStatus::Committed,
                        "same serial not available at second extent");
                    require(instance.authorize_worker_window(next.tick, *pool, error),
                        "second authorization: " + error);
                    const auto bytesBefore = instance.statistics().upload_bytes;
                    require(instance.render_window(targets.src(),
                                targets.dst(),
                                s::WindowDrawMode::Owner,
                                next.tick,
                                error),
                        "changed-extent redraw: " + error);
                    require(instance.statistics().upload_bytes == bytesBefore,
                        "changed-extent redraw uploaded");
                    std::vector<std::uint8_t> second(RGBA_BYTES);
                    read_rgba(targets.framebuffer, second);
                    native_renderer.render(
                        reference[provenance][other], opacity[provenance], shading > 0, targets);
                    read_rgba(targets.native_output_framebuffer, expected);
                    compare_rgba(expected, second, next.tick, shading > 0, errors);
                    changed_extent_same_serial = true;
                    ++compared;
                    break;
                }
                read_rgba(targets.framebuffer, actual);
                native_renderer.render(
                    reference[provenance][aspect], opacity[provenance], shading > 0, targets);
                read_rgba(targets.native_output_framebuffer, expected);
                compare_rgba(expected, actual, tick, shading > 0, errors);
                const auto before = instance.statistics().upload_bytes;
                require(instance.render_window(
                            targets.src(), targets.dst(), s::WindowDrawMode::Owner, tick, error),
                    "redraw: " + error);
                require(instance.statistics().upload_bytes == before, "same serial uploaded again");
                require(!instance.render_window(
                            targets.src(), targets.dst(), s::WindowDrawMode::Replay, tick, error),
                    "read-only replay accepted");
                require(instance.statistics().upload_bytes == before, "denied replay uploaded");
                std::vector<std::uint8_t> unchanged(RGBA_BYTES);
                read_rgba(targets.framebuffer, unchanged);
                require(unchanged == actual, "denied replay changed pixels");
                require(
                    !instance.render_window(
                        targets.src(), targets.dst(), s::WindowDrawMode::Owner, tick + 1, error),
                    "stale owner receipt accepted");
                read_rgba(targets.framebuffer, unchanged);
                require(unchanged == actual && instance.statistics().upload_bytes == before,
                    "stale owner receipt changed pixels or uploads");
                ++compared;
            }
            if (status != s::WindowProjectStatus::Staged)
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
        }
        require(compared > 5, "too few resize poses");
        require(changed_extent_same_serial, "same serial did not redraw at a changed extent");
        std::cout << "resize shading=" << shading << " shine=" << shine << " compared=" << compared
                  << " max-channel=" << errors.max_channel_error
                  << " max-edge=" << errors.max_edge_pixels << '\n';
    }
}  // namespace
int main(int argc, char *const *argv) try {
    if (argc < 2 || argc > 3) return 2;
    const bool es30 = argc == 3 && std::string_view(argv[2]) == "--require-es30";
    resize_replay(argv[1], es30, 0, 0);
    resize_replay(argv[1], es30, .7F, 0);
    resize_replay(argv[1], es30, .7F, .7F);
    return 0;
} catch (const std::exception &error) {
    std::cerr << "resize replay: " << error.what() << '\n';
    return 1;
}

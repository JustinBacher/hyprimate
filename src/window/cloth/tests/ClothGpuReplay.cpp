// Synchronous GPU replay of the window_lifecycle Cloth Move package. There is no worker pool:
// observe, project and owner paint run on this thread against a real GLES context, with compute
// dispatched through the GLES compute backend. Exit 0 pass, 77 skip, 1 fail.
//
// Usage: ClothGpuReplay <manifest> [native|slibs]
//   The manifest is effects/wasm-cloth-gpu/effect.json. Omitting the backend means Auto.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "compute/Compute.hpp"
#include "compute/Types.hpp"
#include "shader/GlesRuntime.hpp"
#include "window/cloth/ClothHandoff.hpp"
#include "window/shared/SheetFrame.hpp"

namespace s = hyprimate::shader;
using hyprimate::Box;

namespace {
    // Canvas is the 640x360 screen; the window source is a 240x135 sheet placed inside it.
    constexpr unsigned CW = 640, CH = 360, W = 240, H = 135;
    constexpr std::uint64_t SEED = 0x7c10a7e5b1d24f3aULL;
    constexpr double DT = 1.0 / 60.0;
    constexpr Box SCREEN{0, 0, CW, CH};
    constexpr Box REST{120, 90, W, H};
    constexpr double STEP_X = 6, STEP_Y = 2;
    constexpr std::uint64_t DRAG_TICKS = 30, MOVED_TICKS = 60, MAX_TICKS = 900;
    constexpr std::size_t CANVAS_BYTES = std::size_t(CW) * CH * 4;

    void check(bool ok, std::string_view operation, const std::string &error) {
        if (!ok) throw std::runtime_error(std::string(operation) + ": " + error);
    }
    void require(bool ok, const std::string &message) {
        if (!ok) throw std::runtime_error(message);
    }
    void box_wire(double (&out)[4], const Box &b) {
        out[0] = b.x;
        out[1] = b.y;
        out[2] = b.w;
        out[3] = b.h;
    }

    // Observation as the host builds it for a translated Move.
    HyprimateWindowObservationV1 observation(
        std::uint64_t tick, const Box &current, const Box &previous, bool moved) {
        HyprimateWindowObservationV1 o{};
        o.tick = tick;
        o.acquisition_seed = SEED;
        o.event_seed = SEED ^ 0xabcdef1234567890ULL;
        o.event = HYPRIMATE_MOVE;
        o.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                     : static_cast<std::uint32_t>(HYPRIMATE_MOVE);
        o.phase = HYPRIMATE_WINDOW_OBSERVE;
        o.flags = HYPRIMATE_WINDOW_MOVEMENT_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
        if (tick == 1) o.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
        if (moved) o.flags |= HYPRIMATE_WINDOW_MOVE_HELD;
        o.delta_s = DT;
        o.event_elapsed_s = static_cast<double>(tick) * DT;
        o.scale = 1;
        box_wire(o.body, current);
        box_wire(o.capture, current);
        box_wire(o.goal_body, current);
        box_wire(o.rest_capture, current);
        box_wire(o.screen, SCREEN);
        box_wire(o.work_area, SCREEN);
        if (moved) {
            o.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
            box_wire(o.motion_from_body, previous);
            box_wire(o.motion_from_capture, previous);
            box_wire(o.motion_body, current);
            box_wire(o.motion_capture, current);
            o.sample_s = DT;
        }
        return o;
    }

    struct Canvas {
        GLuint fbo = 0, tex = 0;
    };
    Canvas make_canvas(unsigned w, unsigned h, GLint filter) {
        Canvas c;
        glGenTextures(1, &c.tex);
        glBindTexture(GL_TEXTURE_2D, c.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glGenFramebuffers(1, &c.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, c.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c.tex, 0);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "framebuffer incomplete");
        return c;
    }
    // Window-sized RGBA texture filled by `pixel(x, y)`.
    template <typename Pixel>
    GLuint make_texture(unsigned w, unsigned h, Pixel pixel) {
        std::vector<std::uint8_t> data(std::size_t(w) * h * 4);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x)
                std::memcpy(&data[(std::size_t(y) * w + x) * 4], pixel(x, y).data(), 4);
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        return tex;
    }

    std::vector<std::uint8_t> read_canvas(GLuint fbo, unsigned width = CW) {
        std::vector<std::uint8_t> pixels(std::size_t(width) * CH * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glReadPixels(0, 0, width, CH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }
    std::size_t differing_pixels(
        const std::vector<std::uint8_t> &a, const std::vector<std::uint8_t> &b) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < CANVAS_BYTES; i += 4)
            if (std::memcmp(&a[i], &b[i], 4) != 0) ++count;
        return count;
    }
    std::size_t opaque_pixels(const std::vector<std::uint8_t> &pixels) {
        std::size_t count = 0;
        for (std::size_t i = 3; i < pixels.size(); i += 4) count += pixels[i] != 0;
        return count;
    }
    std::size_t matte_mass(const std::vector<std::uint8_t> &pixels) {
        std::size_t sum = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) sum += pixels[i];
        return sum;
    }

    hyprimate::compute::GlResolver::Proc resolve_compute(const char *name, void *) noexcept {
        return reinterpret_cast<hyprimate::compute::GlResolver::Proc>(eglGetProcAddress(name));
    }
    bool compute_context_current(void *owner) noexcept {
        return owner && eglGetCurrentContext() == *static_cast<EGLContext *>(owner);
    }

    int run(const std::string &manifest, hyprimate::compute::Backend backend) {
        auto loaded = s::load_package(manifest);
        require(static_cast<bool>(loaded), loaded ? "" : loaded.error());
        require(bool(loaded->window_lifecycle), "missing window lifecycle");
        auto &schedule = loaded->window_lifecycle->compute_schedule;
        require(!schedule.empty(), "missing GPU schedule");
        // Every group at its own repeat limit exceeds the per-draw dispatch bound.
        const auto original = schedule;
        for (auto &each : schedule) each.repeat = s::MAX_ITERATIONS;
        require(!s::validate_package(*loaded), "accepted an oversized dispatch schedule");
        schedule = original;
        auto &group = *std::ranges::max_element(schedule, {}, &s::ComputeGroup::repeat);
        auto &slot = group.passes.front();
        const auto kernel = slot;
        slot = loaded->passes.size() - 1;
        require(!s::validate_package(*loaded), "accepted a raster pass in the solver schedule");
        slot = kernel;
        auto values = s::parameter_values(*loaded);
        require(static_cast<bool>(values), values ? "" : values.error());
        const auto index_of = [&](std::string_view name) {
            const auto it = std::ranges::find(loaded->parameters, name, &s::Parameter::name);
            require(it != loaded->parameters.end(), "missing parameter " + std::string(name));
            return static_cast<std::size_t>(it - loaded->parameters.begin());
        };
        values->at(index_of("springiness")).numbers[0] = 0.1;
        values->at(index_of("strength")).numbers[0] = 0.65;

        EGLContext owner = eglGetCurrentContext();
        const hyprimate::compute::GlResolver compute_resolver{
            resolve_compute, compute_context_current, &owner};
        s::Program program;
        std::string error;
        const bool program_ready = program.initialize_window(
            std::move(*loaded), *values, error, eglGetProcAddress, compute_resolver, backend);
        check(program_ready, "package initialize", error);
        s::Instance instance;
        instance.profile_wasm(true);
        const bool instance_ready = instance.initialize(program, W, H, error);
        check(instance_ready, "instance initialize", error);

        // Window-sized source and shape (the blur shape is the window alpha, opaque inside).
        const GLuint source_tex = make_texture(W, H, [](unsigned x, unsigned y) {
            return std::array<std::uint8_t, 4>{
                std::uint8_t(x * 255 / (W - 1)), std::uint8_t(y * 255 / (H - 1)), 180, 255};
        });
        const GLuint shape_tex = make_texture(W, H, [](unsigned, unsigned) {
            return std::array<std::uint8_t, 4>{255, 255, 255, 255};
        });
        const s::Source source{source_tex, W, H};
        const s::Source shape{shape_tex, W, H};

        // Canvas target and matte target, both screen-sized. The window is centred on the
        // canvas as in BubbleLifecycleReplay; the pose from the guest positions it on screen.
        const Canvas canvas = make_canvas(CW, CH, GL_NEAREST);
        const Canvas matte = make_canvas(CW, CH, GL_NEAREST);
        const double left = (CW - W) * .5, top = (CH - H) * .5;
        s::Target target{canvas.fbo, canvas.tex, CW, CH};
        target.domain = {float(-left / W), float(-top / H), float(CW) / W, float(CH) / H};
        target.clear_before_render = true;
        target.private_output = s::PrivateOutput{CW, CH, 2 * CANVAS_BYTES};
        const s::WindowMatteTarget pair{matte.fbo, matte.tex, &shape};

        Box capture = REST, previous = REST;
        std::vector<std::uint8_t> first_frame, last_frame;
        bool handoff_checked = false, pose_moved = false, matte_seen = false;
        Box rest_pose{}, drag_pose{};
        std::uint64_t tick = 1;
        std::string end_status = "running";
        for (; tick <= MAX_TICKS; ++tick) {
            const bool moved = tick <= MOVED_TICKS;
            previous = capture;
            if (moved) {
                const double direction = tick <= DRAG_TICKS ? 1 : -1;
                capture.x += STEP_X * direction;
                capture.y += STEP_Y * direction;
            }
            auto wire = observation(tick, capture, previous, moved);
            // Exercise a no-step update, a single tick, then the normal two-tick cadence.
            if (tick == 2 || tick == 3) wire.delta_s = DT / 4;
            if (tick == 4) wire.delta_s = DT / 2;
            HyprimateWindowStepResultV1 result{};
            const bool observed = instance.observe_window(wire, *values, result, error);
            check(observed, "observe tick " + std::to_string(tick), error);
            if (result.status != HYPRIMATE_WINDOW_DRAW) {
                // The guest finishes the quiet settle with NATIVE or COMPLETE.
                require(result.status == HYPRIMATE_WINDOW_COMPLETE ||
                            result.status == HYPRIMATE_WINDOW_NATIVE,
                    "unexpected terminal status " + std::to_string(result.status) + " at tick " +
                        std::to_string(tick));
                end_status = result.status == HYPRIMATE_WINDOW_COMPLETE ? "COMPLETE" : "NATIVE";
                break;
            }

            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = SEED;
            frame.event = s::Event::Move;
            frame.elapsed = static_cast<float>(wire.event_elapsed_s);
            frame.delta = static_cast<float>(tick == 2 || tick == 3 ? DT / 4
                                             : tick == 4            ? DT / 2
                                                                    : DT);
            frame.width = W;
            frame.height = H;
            frame.scale = 1;
            frame.geometry = {float(capture.x), float(capture.y), float(W), float(H)};
            frame.previous_geometry = {float(previous.x), float(previous.y), float(W), float(H)};
            frame.held = moved;
            const bool projected = instance.project_window(wire, frame, error);
            check(projected, "project tick " + std::to_string(tick), error);

            const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
            require(pose, "missing staged pose at tick " + std::to_string(tick));
            if (tick == 1) rest_pose = {pose->pose.bounds[0], pose->pose.bounds[1], W, H};
            if (tick == DRAG_TICKS) {
                drag_pose = {pose->pose.bounds[0], pose->pose.bounds[1], W, H};
                // The pose must follow the drag: it moved from rest by a real amount.
                pose_moved = std::abs(drag_pose.x - rest_pose.x) > 1 ||
                             std::abs(drag_pose.y - rest_pose.y) > 1;
            }

            // Owner paint with matte, advancing the simulation exactly once per tick.
            const bool owner_ok = instance.render_window_pair(
                source, target, s::WindowDrawMode::Owner, tick, &pair, error);
            check(owner_ok, "owner pair render tick " + std::to_string(tick), error);
            if (tick <= 5 || tick == DRAG_TICKS || tick > MOVED_TICKS)
                last_frame = read_canvas(canvas.fbo);
            if (tick == 2)
                require(last_frame == first_frame, "fractional tick advanced the solver");
            if (tick == 1) first_frame = last_frame;
            if (tick == 5) require(opaque_pixels(last_frame) > 0, "window not visible by frame 5");

            if (moved && tick == DRAG_TICKS) {
                const auto owner_matte = read_canvas(matte.fbo);
                matte_seen = matte_mass(owner_matte) > 0;
                require(differing_pixels(last_frame, first_frame) > 0, "cloth did not deform");
                // Motion handoff: deformation and nonzero velocities, decodable by the handoff.
                auto handoff = instance.take_window_handoff();
                require(handoff.bytes.size() == hyprimate::cloth_detail::handoff::Bytes,
                    "handoff size " + std::to_string(handoff.bytes.size()));
                hyprimate::cloth_detail::handoff::Buffer buffer{};
                std::memcpy(buffer.data(), handoff.bytes.data(), buffer.size());
                hyprimate::SheetGrid positions{}, velocities{};
                double opacity = 0, springiness = 0;
                const bool decoded = hyprimate::cloth_detail::handoff::decode(
                    buffer, handoff.serial, positions, velocities, opacity, springiness);
                require(decoded, "handoff decode failed");
                require(std::abs(springiness - 0.1) < 1e-6, "handoff springiness mismatch");
                bool deformed = false, moving = false;
                for (std::size_t i = 0; i < positions.size(); ++i) {
                    deformed |= std::abs(positions[i].z) > 1e-4;
                    moving |= std::abs(velocities[i].x) + std::abs(velocities[i].y) +
                                  std::abs(velocities[i].z) >
                              1e-6;
                }
                require(deformed, "handoff positions are not deformed");
                require(moving, "handoff velocities are all zero");
                handoff_checked = true;

                // Stable replay during the drag: Replay must not advance or upload anything.
                const auto before = instance.statistics().upload_bytes;
                const auto calls = instance.wasm_statistics().host_calls;
                const auto updates = instance.statistics().update_passes;
                Canvas replay_color = make_canvas(CW / 2, CH, GL_NEAREST);
                Canvas replay_matte = make_canvas(CW / 2, CH, GL_NEAREST);
                s::Target replay_target = target;
                replay_target.framebuffer = replay_color.fbo;
                replay_target.texture = replay_color.tex;
                replay_target.width = CW / 2;
                replay_target.private_output = s::PrivateOutput{CW / 2, CH, CANVAS_BYTES};
                replay_target.domain[2] = float(CW / 2) / W;
                const s::WindowMatteTarget replay_pair{replay_matte.fbo, replay_matte.tex, &shape};
                for (unsigned offset : {0U, CW / 2}) {
                    replay_target.domain[0] = float((offset - left) / W);
                    const bool replayed = instance.render_window_pair(source,
                        replay_target,
                        s::WindowDrawMode::Replay,
                        tick,
                        &replay_pair,
                        error);
                    check(replayed, "replay tick " + std::to_string(tick), error);
                    const auto replay_frame = read_canvas(replay_color.fbo, CW / 2);
                    const auto replay_matte_pixels = read_canvas(replay_matte.fbo, CW / 2);
                    require(opaque_pixels(replay_frame) > 0, "replay half color is empty");
                    require(matte_mass(replay_matte_pixels) > 0, "replay half matte is empty");
                    // Separately rasterized viewports can differ slightly near
                    // triangle edges, so allow a small tolerance instead of
                    // requiring an exact match with the owner's crop.
                    const auto count_crop_mismatches = [&](const std::vector<std::uint8_t> &half,
                                                           const std::vector<std::uint8_t> &full) {
                        std::size_t count = 0;
                        for (unsigned y = 0; y < CH; ++y) {
                            for (unsigned x = 0; x < CW / 2; ++x) {
                                const std::size_t half_offset = (std::size_t(y) * (CW / 2) + x) * 4;
                                const std::size_t full_offset =
                                    (std::size_t(y) * CW + offset + x) * 4;
                                bool differs = false;
                                for (unsigned channel = 0; channel < 4; ++channel) {
                                    if (std::abs(int(half[half_offset + channel]) -
                                                 int(full[full_offset + channel])) > 2) {
                                        differs = true;
                                        break;
                                    }
                                }
                                count += differs;
                            }
                        }
                        return count;
                    };
                    const std::size_t color_mismatches =
                        count_crop_mismatches(replay_frame, last_frame);
                    require(color_mismatches <= (CW / 2) * CH / 200,
                        "replay color differs from owner crop: " +
                            std::to_string(color_mismatches) + " mismatches at half offset " +
                            std::to_string(offset));
                    const std::size_t matte_mismatches =
                        count_crop_mismatches(replay_matte_pixels, owner_matte);
                    require(matte_mismatches <= (CW / 2) * CH / 200,
                        "replay matte differs from owner crop: " +
                            std::to_string(matte_mismatches) + " mismatches at half offset " +
                            std::to_string(offset));
                }
                require(instance.statistics().upload_bytes == before &&
                            instance.wasm_statistics().host_calls == calls &&
                            instance.statistics().update_passes == updates,
                    "replay advanced the guest or uploaded state");
                glDeleteFramebuffers(1, &replay_color.fbo);
                glDeleteTextures(1, &replay_color.tex);
                glDeleteFramebuffers(1, &replay_matte.fbo);
                glDeleteTextures(1, &replay_matte.tex);
            }
        }

        require(tick > MOVED_TICKS, "guest finished before the quiet settle");
        require(end_status != "running",
            "guest did not reach COMPLETE or NATIVE within " + std::to_string(MAX_TICKS) +
                " ticks");
        require(handoff_checked, "no motion handoff was taken");
        require(pose_moved, "staged pose did not follow the drag");
        require(opaque_pixels(last_frame) > 0, "final deformed output is blank");
        require(
            differing_pixels(last_frame, first_frame) == 0, "settle did not restore flat geometry");
        require(matte_seen, "owner matte was never painted");
        std::fprintf(stderr,
            "PASS: window_lifecycle Cloth GPU replay (%s), %llu ticks, ended %s\n",
            backend == hyprimate::compute::Backend::Native  ? "native"
            : backend == hyprimate::compute::Backend::Slibs ? "slibs"
                                                            : "auto",
            static_cast<unsigned long long>(tick),
            end_status.c_str());
        return 0;
    }
}  // namespace

int main(int argc, char **argv) try {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <manifest> [native|slibs]\n", argv[0]);
        return 1;
    }
    hyprimate::compute::Backend backend = hyprimate::compute::Backend::Auto;
    if (argc >= 3) {
        const std::string_view name = argv[2];
        if (name == "native")
            backend = hyprimate::compute::Backend::Native;
        else if (name == "slibs")
            backend = hyprimate::compute::Backend::Slibs;
        else {
            std::fprintf(stderr, "unknown backend %s\n", argv[2]);
            return 1;
        }
    }
    gl_harness::CContext context(CW, CH);
    if (!context.valid()) {
        std::fprintf(stderr, "SKIP: no EGL GLES3 context\n");
        return 77;
    }
    GLint major = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    if (major < 3) {
        std::fprintf(stderr, "SKIP: requires GLES 3.0\n");
        return 77;
    }
    return run(argv[1], backend);
} catch (const std::exception &e) {
    const std::string_view message = e.what();
    if (message.starts_with("SKIP:")) {
        std::fprintf(stderr, "%s\n", e.what());
        return 77;
    }
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
}

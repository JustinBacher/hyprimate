// Actual-Cloth fault isolation for the Move (wasm-cloth) and Resize
// (wasm-cloth-resize) worker packages.
//
// The generic hostile-guest cases in WasmPackageTests exercise compute/index
// passes, not the Cloth window-worker path. Here the real package manifests,
// guests, meshes and shaders are driven through the compositor-facing
// Instance API (observe/project/authorize/render_window) and faults are
// injected into the Cloth package itself:
//   trap     - `unreachable` inserted at the guest `simulate` entry point
//   fuel     - worker fuel_per_quantum narrowed to a single unit
//   bad pose - mesh vertex count narrowed below the indices the guest writes
// A faulted instance must retire without touching the target (sentinel pixels
// byte-identical), refuse Owner and Replay draws afterwards, and leave a
// healthy sibling instance of the same package rendering normally. Open/Close
// lifecycle failures are intentionally out of scope.
//
//   shader-cloth-fault-tests <wasm-cloth-dir> <wasm-cloth-resize-dir> [--require-es30]
#define main cloth_move_replay_main
#include "ClothPackageReplay.cpp"
#undef main

namespace {

    struct Outcome {
        bool rendered = false;
        bool ended = false;  // project Error / Complete, or a rejected observe/authorize/render
        std::string error;
    };

    // Drive one instance tick by tick (mirroring ClothPackageReplay) until its
    // first successful Owner draw or until the host ends the instance.
    Outcome drive(s::Instance &instance,
        wasm::WindowWorkerPool &pool,
        const Targets &targets,
        const s::Values &defaults,
        bool resize) {
        Outcome outcome;
        Box capture = REST;
        const auto source = targets.src();
        const auto target = targets.dst();
        for (std::uint64_t tick = 1; tick <= 90 && !outcome.rendered && !outcome.ended; ++tick) {
            const Box previous = capture;
            if (resize) {
                capture.x += tick < 12 ? -4.25 : 4.25;
                capture.y += tick < 12 ? -2.125 : 2.125;
                capture.w = tick % 2 ? 640 : 620.375;
                capture.h = tick % 2 ? 360 : 380.625;
            } else {
                capture.x += 8;
                capture.y += 3;
            }
            auto wire = observation(tick, capture, previous, true);
            if (resize) {
                wire.event = HYPRIMATE_RESIZE;
                wire.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                                : static_cast<std::uint32_t>(HYPRIMATE_RESIZE);
                wire.flags &= ~HYPRIMATE_WINDOW_MOVE_HELD;
                wire.flags |= HYPRIMATE_WINDOW_RESIZE_HELD;
                wire.motion_flags |= HYPRIMATE_WINDOW_RESIZED;
            }
            wire.scale = 1;  // normalized v3 workers are scale-1 only
            std::string error;
            HyprimateWindowStepResultV1 step{};
            if (!instance.observe_window(wire, defaults, step, error)) {
                outcome.ended = true;
                outcome.error = error;
                break;
            }
            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = SEED;
            frame.event = resize ? s::Event::Resize : s::Event::Move;
            frame.elapsed = static_cast<float>(wire.event_elapsed_s);
            frame.delta = static_cast<float>(DT);
            frame.width = static_cast<float>(capture.w);
            frame.height = static_cast<float>(capture.h);
            frame.scale = 1;
            frame.geometry = {static_cast<float>(capture.x),
                static_cast<float>(capture.y),
                static_cast<float>(capture.w),
                static_cast<float>(capture.h)};
            frame.previous_geometry = {static_cast<float>(previous.x),
                static_cast<float>(previous.y),
                static_cast<float>(previous.w),
                static_cast<float>(previous.h)};
            frame.held = true;
            const auto status = instance.project_worker_window(wire, frame, error);
            if (status == s::WindowProjectStatus::Error ||
                status == s::WindowProjectStatus::Complete) {
                outcome.ended = true;
                outcome.error = error;
                break;
            }
            if (!instance.authorize_worker_window(tick, pool, error)) {
                outcome.ended = true;
                outcome.error = error;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (status == s::WindowProjectStatus::Staged ||
                status == s::WindowProjectStatus::Committed) {
                if (instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error)) {
                    outcome.rendered = true;
                } else {
                    outcome.ended = true;
                    outcome.error = error;
                }
            }
        }
        return outcome;
    }

    std::vector<std::uint8_t> sentinel(const Targets &targets) {
        glBindFramebuffer(GL_FRAMEBUFFER, targets.framebuffer);
        glClearColor(0.25F, 0.5F, 0.75F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        std::vector<std::uint8_t> pixels(RGBA_BYTES);
        read_rgba(targets.framebuffer, pixels);
        return pixels;
    }

    std::vector<std::uint8_t> snapshot(const Targets &targets) {
        std::vector<std::uint8_t> pixels(RGBA_BYTES);
        read_rgba(targets.framebuffer, pixels);
        return pixels;
    }

    // Insert `unreachable` (0x00) as the first instruction of the exported
    // `simulate` function. Code/data offsets are internal to the code section,
    // so growing the function body and code section by one byte (same-width LEB
    // fields) keeps the module valid and traps on the first guest entry.
    bool patch_simulate_to_trap(std::string &wasm) {
        const auto uleb = [&wasm](std::size_t &at, std::uint64_t &value) {
            value = 0;
            unsigned shift = 0;
            while (at < wasm.size()) {
                const auto byte = static_cast<unsigned char>(wasm[at++]);
                value |= std::uint64_t{byte & 0x7fU} << shift;
                if (!(byte & 0x80)) return true;
                shift += 7;
            }
            return false;
        };
        const auto put_uleb_same_width =
            [&wasm](std::size_t at, std::size_t width, std::uint64_t value) {
                for (std::size_t i = 0; i < width; ++i) {
                    auto byte = static_cast<unsigned char>(value & 0x7f);
                    value >>= 7;
                    if (i + 1 < width) byte |= 0x80;
                    wasm[at + i] = static_cast<char>(byte);
                }
            };
        const auto fits_same_width = [](std::uint64_t value, std::size_t width) {
            return width >= 8 || value < (std::uint64_t{1} << (7 * width));
        };
        std::uint64_t imported_funcs = 0, simulate_index = UINT64_MAX;
        std::size_t section_size_at = 0, section_size_width = 0;
        std::size_t body_size_at = 0, body_size_width = 0, insert_at = 0;
        std::size_t at = 8;  // wasm magic + version
        while (at < wasm.size()) {
            const auto section = static_cast<unsigned char>(wasm[at++]);
            const std::size_t field_at = at;
            std::uint64_t size = 0;
            if (!uleb(at, size)) return false;
            const std::size_t content = at;
            const std::size_t end = content + static_cast<std::size_t>(size);
            if (section == 2) {
                std::uint64_t count = 0;
                if (!uleb(at, count)) return false;
                for (std::uint64_t i = 0; i < count; ++i) {
                    for (int name = 0; name < 2; ++name) {
                        std::uint64_t length = 0;
                        if (!uleb(at, length)) return false;
                        at += static_cast<std::size_t>(length);
                    }
                    const auto kind = static_cast<unsigned char>(wasm[at++]);
                    if (kind == 0) {
                        ++imported_funcs;
                        std::uint64_t type = 0;
                        if (!uleb(at, type)) return false;
                    } else if (kind == 1) {
                        ++at;  // element type
                        std::uint64_t flags = 0, ignored = 0;
                        if (!uleb(at, flags) || !uleb(at, ignored)) return false;
                        if (flags & 1) {
                            if (!uleb(at, ignored)) return false;
                        }
                    } else if (kind == 2) {
                        std::uint64_t flags = 0, ignored = 0;
                        if (!uleb(at, flags) || !uleb(at, ignored)) return false;
                        if (flags & 1) {
                            if (!uleb(at, ignored)) return false;
                        }
                    } else if (kind == 3) {
                        at += 2;  // value type + mutability
                    } else {
                        return false;
                    }
                }
            } else if (section == 7) {
                std::uint64_t count = 0;
                if (!uleb(at, count)) return false;
                for (std::uint64_t i = 0; i < count; ++i) {
                    std::uint64_t length = 0;
                    if (!uleb(at, length)) return false;
                    const std::string name = wasm.substr(at, static_cast<std::size_t>(length));
                    at += static_cast<std::size_t>(length);
                    const auto kind = static_cast<unsigned char>(wasm[at++]);
                    std::uint64_t index = 0;
                    if (!uleb(at, index)) return false;
                    if (name == "simulate" && kind == 0) simulate_index = index;
                }
            } else if (section == 10) {
                if (simulate_index == UINT64_MAX || simulate_index < imported_funcs) return false;
                section_size_at = field_at;
                section_size_width = at - field_at;
                if (!fits_same_width(size + 1, section_size_width)) return false;
                std::uint64_t count = 0;
                if (!uleb(at, count)) return false;
                const std::uint64_t target = simulate_index - imported_funcs;
                for (std::uint64_t i = 0; i < count; ++i) {
                    const std::size_t field = at;
                    std::uint64_t body_size = 0;
                    if (!uleb(at, body_size)) return false;
                    if (i == target) {
                        body_size_at = field;
                        body_size_width = at - field;
                        if (!fits_same_width(body_size + 1, body_size_width)) return false;
                        std::uint64_t groups = 0;
                        if (!uleb(at, groups)) return false;
                        for (std::uint64_t group = 0; group < groups; ++group) {
                            std::uint64_t run_length = 0;
                            if (!uleb(at, run_length)) return false;
                            ++at;  // value type
                        }
                        insert_at = at;
                        put_uleb_same_width(body_size_at, body_size_width, body_size + 1);
                        put_uleb_same_width(section_size_at, section_size_width, size + 1);
                        wasm.insert(insert_at, 1, '\0');
                        return true;
                    }
                    at += static_cast<std::size_t>(body_size);
                }
                return false;
            }
            at = end;
        }
        return false;
    }

    enum class Fault { Trap, Fuel, BadPose };

    void fault_case(const char *manifest,
        bool resize,
        Fault fault,
        const char *name,
        wasm::WindowWorkerPool &pool,
        const Targets &targets) {
        auto loaded = s::load_package((std::string(manifest) + "/effect.json").c_str());
        require(static_cast<bool>(loaded), loaded ? "" : loaded.error());
        auto defaults = s::parameter_values(*loaded);
        require(static_cast<bool>(defaults), defaults ? "" : defaults.error());

        // Healthy sibling program from the same unmutated package.
        s::Program healthy;
        std::string error;
        {
            auto copy = loaded;
            require(
                healthy.initialize_window(std::move(*copy), *defaults, error, eglGetProcAddress),
                "healthy program: " + error);
        }

        if (fault == Fault::Trap) {
            require(patch_simulate_to_trap(loaded->wasm), "could not patch simulate to trap");
        } else if (fault == Fault::Fuel) {
            require(loaded->window_lifecycle.has_value(), "cloth package has no worker lifecycle");
            loaded->window_lifecycle->worker_fuel_per_quantum = 1;
        } else {
            require(!loaded->meshes.empty() && loaded->meshes.front().count > 6,
                "cloth mesh count too small to narrow");
            loaded->meshes.front().count = 6;  // guest indices reach 3248
        }

        s::Program program;
        require(program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress),
            std::string("faulted program (" + std::string(name) + "): ") + error);
        s::Instance bad;
        require(bad.initialize(program, WIDTH, HEIGHT, error),
            std::string("faulted instance (") + name + "): " + error);

        const auto before = sentinel(targets);
        const auto outcome = drive(bad, pool, targets, *defaults, resize);
        std::printf("%s fault=%s ended=%d rendered=%d error=%s\n",
            resize ? "resize" : "move",
            name,
            outcome.ended ? 1 : 0,
            outcome.rendered ? 1 : 0,
            outcome.error.c_str());
        require(!outcome.rendered, std::string(name) + ": faulted Cloth instance rendered");
        require(outcome.ended, std::string(name) + ": faulted Cloth instance never retired");
        require(snapshot(targets) == before,
            std::string(name) + ": faulted Cloth instance touched the target");

        const auto source = targets.src();
        const auto target = targets.dst();
        require(!bad.render_window(source, target, s::WindowDrawMode::Owner, 91, error),
            std::string(name) + ": retired instance accepted an Owner draw");
        require(!bad.render_window(source, target, s::WindowDrawMode::Replay, 91, error),
            std::string(name) + ": retired instance accepted a Replay draw");
        require(
            snapshot(targets) == before, std::string(name) + ": retired draw touched the target");
        require(glGetError() == GL_NO_ERROR, std::string(name) + ": GL error after fault");

        // A healthy sibling of the same package must still render.
        s::Instance sibling;
        require(sibling.initialize(healthy, WIDTH, HEIGHT, error), "sibling initialize: " + error);
        const auto healthy_outcome = drive(sibling, pool, targets, *defaults, resize);
        require(healthy_outcome.rendered,
            std::string(name) +
                ": healthy sibling did not render after fault: " + healthy_outcome.error);
        require(
            snapshot(targets) != before, std::string(name) + ": sibling draw left sentinel pixels");
        std::printf("%s fault=%s sibling rendered\n", resize ? "resize" : "move", name);
    }

    void healthy_control(
        const char *manifest, bool resize, wasm::WindowWorkerPool &pool, const Targets &targets) {
        auto loaded = s::load_package((std::string(manifest) + "/effect.json").c_str());
        require(static_cast<bool>(loaded), loaded ? "" : loaded.error());
        auto defaults = s::parameter_values(*loaded);
        require(static_cast<bool>(defaults), defaults ? "" : defaults.error());
        s::Program program;
        std::string error;
        require(program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress),
            "healthy program: " + error);
        s::Instance instance;
        require(instance.initialize(program, WIDTH, HEIGHT, error), "healthy instance: " + error);
        const auto before = sentinel(targets);
        const auto outcome = drive(instance, pool, targets, *defaults, resize);
        require(outcome.rendered, "healthy Cloth instance did not render: " + outcome.error);
        require(snapshot(targets) != before, "healthy Cloth draw left sentinel pixels");
        std::printf("%s healthy control rendered\n", resize ? "resize" : "move");
    }

    void run_package(const char *manifest, bool resize, bool require_es30) {
        gl_harness::CContext context(WIDTH, HEIGHT);
        require(context.valid(), "SKIP: no GLES context");
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (require_es30 && (major != 3 || minor != 0))
            throw std::runtime_error("SKIP: requires actual GLES 3.0");
        Targets targets;
        auto pool = s::make_window_worker_pool();
        require(static_cast<bool>(pool), "cannot create the worker pool");
        healthy_control(manifest, resize, *pool, targets);
        fault_case(manifest, resize, Fault::Trap, "trap", *pool, targets);
        fault_case(manifest, resize, Fault::Fuel, "fuel", *pool, targets);
        fault_case(manifest, resize, Fault::BadPose, "bad_pose", *pool, targets);
    }

}  // namespace

int main(int argc, char **argv) try {
    const bool es30 = argc == 4 && std::string_view(argv[3]) == "--require-es30";
    if (argc != 3 && !es30) {
        std::fprintf(stderr,
            "usage: %s <wasm-cloth-dir> <wasm-cloth-resize-dir> [--require-es30]\n",
            argv[0]);
        return 2;
    }
    run_package(argv[1], false, es30);
    run_package(argv[2], true, es30);
    return 0;
} catch (const std::exception &e) {
    if (std::string_view(e.what()).starts_with("SKIP:")) {
        std::fprintf(stderr, "%s\n", e.what());
        return 77;
    }
    std::fprintf(stderr, "Cloth fault tests: %s\n", e.what());
    return 1;
}

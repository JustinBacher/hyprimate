#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "shared/ScopeExit.hpp"
#include "wasm/WindowWorker.hpp"

namespace {
    namespace s = hyprimate::shader;
    namespace w = hyprimate::wasm;
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using Pixel = std::array<unsigned char, 4>;
    constexpr unsigned WIDTH = 160, HEIGHT = 120, PAD = 48;
    constexpr unsigned OUT_WIDTH = WIDTH + 2 * PAD, OUT_HEIGHT = HEIGHT + 2 * PAD;
    constexpr double DT = 1.0 / 240.0, DURATION = 1.6;

    void require(bool ok, const std::string &message) {
        if (!ok) throw std::runtime_error(message);
    }

    template <typename Predicate>
    void await(Predicate condition, const char *timeout_message) {
        const auto deadline = Clock::now() + 5s;
        while (!condition()) {
            require(Clock::now() < deadline, timeout_message);
            std::this_thread::sleep_for(2ms);
        }
    }

    struct Image {
        GLuint texture{}, framebuffer{};

        Image(unsigned width, unsigned height) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "Paper worker fixture framebuffer is incomplete");
        }
        ~Image() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        Image(const Image &) = delete;
        Image &operator=(const Image &) = delete;

        void clear(const std::array<GLfloat, 4> &color) const {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearBufferfv(GL_COLOR, 0, color.data());
        }
    };

    void extent(double (&box)[4], double x, double y, double width, double height) {
        box[0] = x;
        box[1] = y;
        box[2] = width;
        box[3] = height;
    }

    struct Owner {
        s::Instance instance;
        std::uint64_t tick = 0, drawn_tick = 0;
        double elapsed = 0;

        s::WindowProjectStatus project(
            const s::Values &values, double delta, unsigned width, std::string &error) {
            ++tick;
            elapsed += delta;
            HyprimateWindowObservationV1 observation{};
            observation.tick = tick;
            observation.acquisition_seed = 37;
            observation.event_seed = 41;
            observation.event = HyprimateClose;
            observation.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            observation.phase = HyprimateWindowObserve;
            observation.flags = HyprimateWindowDying;
            if (tick == 1) observation.flags |= HyprimateWindowEventEntry;
            observation.scale = 1;
            observation.delta_s = observation.sample_s = delta;
            observation.event_elapsed_s = elapsed;
            observation.requested_duration_s = DURATION;
            extent(observation.body, 100, 100, width, HEIGHT);
            extent(observation.goal_body, 100, 100, width, HEIGHT);
            extent(observation.capture, 0, 0, width, HEIGHT);
            extent(observation.rest_capture, 0, 0, width, HEIGHT);
            extent(observation.screen, 0, 0, 1280, 960);
            extent(observation.work_area, 0, 0, 1280, 960);
            HyprimateWindowStepResultV1 step{};
            if (!instance.observe_window(observation, values, step, error))
                throw std::runtime_error("Paper worker Observe: " + error);
            require(step.status == HyprimateWindowDraw, "Paper Close did not request a draw");
            const s::Frame frame{.tick = tick,
                .event = s::Event::Close,
                .elapsed = static_cast<float>(elapsed),
                .delta = static_cast<float>(delta),
                .duration = static_cast<float>(DURATION),
                .width = static_cast<float>(width),
                .height = HEIGHT,
                .scale = 1,
                .geometry = {0, 0, static_cast<float>(width), HEIGHT}};
            observation.phase = HyprimateWindowProject;
            observation.delta_s = 0;
            return instance.project_worker_window(observation, frame, error);
        }
    };

    // Stop a real worker invocation, rather than relying on a race with the solver.
    struct Gate {
        std::atomic<bool> armed{}, entered{}, opened{};

        static void before_invocation(void *context) noexcept {
            auto &gate = *static_cast<Gate *>(context);
            if (!gate.armed.exchange(false)) return;
            gate.entered.store(true);
            gate.opened.wait(false);
        }
        void open() noexcept {
            opened.store(true);
            opened.notify_all();
        }
    };

    void exercise_workers(s::Program &program, const s::Values &values) {
        const Image capture(WIDTH, HEIGHT), output(OUT_WIDTH, OUT_HEIGHT);
        capture.clear({0.7F, 0.4F, 0.2F, 1.F});
        const s::Source source{.texture = capture.texture, .width = WIDTH, .height = HEIGHT};
        const s::Target target{.framebuffer = output.framebuffer,
            .texture = output.texture,
            .width = OUT_WIDTH,
            .height = OUT_HEIGHT,
            .domain = {-float(PAD) / WIDTH,
                -float(PAD) / HEIGHT,
                float(OUT_WIDTH) / WIDTH,
                float(OUT_HEIGHT) / HEIGHT},
            .clear_before_render = true};
        const auto read = [&] {
            std::vector<Pixel> pixels(OUT_WIDTH * OUT_HEIGHT);
            glBindFramebuffer(GL_FRAMEBUFFER, output.framebuffer);
            glReadPixels(0, 0, OUT_WIDTH, OUT_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };

        Gate gate;
        w::WindowWorkerPool pool{
            1, {.context = &gate, .before_invocation = Gate::before_invocation}};
        std::string error;
        const auto initialize = [&](Owner &owner) {
            if (!owner.instance.initialize(program, WIDTH, HEIGHT, error))
                throw std::runtime_error("Paper worker instance: " + error);
        };
        const auto authorize = [&](Owner &owner) {
            if (!owner.instance.authorize_worker_window(owner.tick, pool, error))
                throw std::runtime_error("Paper worker authorization: " + error);
        };
        const auto draw_next = [&](Owner &owner) {
            const auto previous = owner.instance.window_worker_serial(false);
            await(
                [&] {
                    const auto result = owner.project(values, owner.tick ? DT : 0, WIDTH, error);
                    require(result != s::WindowProjectStatus::Error &&
                                result != s::WindowProjectStatus::Complete,
                        "Paper worker failed before drawing: " + error);
                    authorize(owner);
                    if (result != s::WindowProjectStatus::Staged) return false;
                    require(owner.instance.window_worker_serial(true) > previous,
                        "Paper worker did not stage a new serial");
                    output.clear({0.F, 0.F, 0.F, 0.F});
                    if (!owner.instance.render_window(
                            source, target, s::WindowDrawMode::Owner, owner.tick, error))
                        throw std::runtime_error("Paper worker draw: " + error);
                    owner.drawn_tick = owner.tick;
                    return true;
                },
                "Paper worker did not publish a drawable Close frame");
            require(std::ranges::any_of(read(), [](const Pixel &pixel) { return pixel[3] > 0; }),
                "Paper worker did not render visible output");
        };
        const auto reject_stale = [&](Owner &owner) {
            output.clear({0.25F, 0.5F, 0.75F, 1.F});
            const auto sentinel = read();
            for (const auto tick : {owner.drawn_tick, owner.tick}) {
                for (const auto mode : {s::WindowDrawMode::Owner, s::WindowDrawMode::Replay}) {
                    require(!owner.instance.render_window(source, target, mode, tick, error),
                        "cancelled or faulted Paper worker accepted a stale draw");
                    require(read() == sentinel, "a rejected Paper draw touched its output");
                }
            }
        };

        Owner cancelled;
        const hyprimate::ScopeExit unblock{[&]() noexcept { gate.open(); }};
        initialize(cancelled);
        draw_next(cancelled);
        gate.armed.store(true);
        require(cancelled.project(values, DT, WIDTH, error) != s::WindowProjectStatus::Error,
            "could not queue a Paper Close update for cancellation");
        authorize(cancelled);
        await([&] { return gate.entered.load(); }, "Paper worker never took the queued invocation");
        cancelled.instance.revoke_window_worker();
        reject_stale(cancelled);
        gate.open();

        Owner survivor, faulted;
        initialize(survivor);
        draw_next(survivor);
        // The same lane has since published for a different owner.
        reject_stale(cancelled);
        initialize(faulted);
        draw_next(faulted);
        // The host accepts matching Observe/Project geometry. The real Close guest rejects
        // a changed extent on ADVANCE after committing its initial capture size.
        require(faulted.project(values, DT, WIDTH + 1, error) != s::WindowProjectStatus::Error,
            "incompatible Paper update was not dispatched to the guest");
        authorize(faulted);
        await(
            [&] {
                const auto result = faulted.project(values, 0, WIDTH + 1, error);
                if (result != s::WindowProjectStatus::Error) return false;
                require(error == "worker window lease was revoked or execution failed",
                    "Paper worker failed outside guest execution: " + error);
                return true;
            },
            "incompatible Paper Close update did not fault the guest");
        reject_stale(faulted);
        draw_next(survivor);
        Owner replacement;
        initialize(replacement);
        draw_next(replacement);
        require(glGetError() == GL_NO_ERROR, "unexpected GL error in Paper worker test");
    }
}  // namespace

int main(int argc, char **argv) try {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s effect.json\n", argv[0]);
        return 2;
    }
    const gl_harness::CContext context(OUT_WIDTH, OUT_HEIGHT);
    if (!context.valid()) return 77;
    auto package = s::load_package(argv[1]);
    if (!package) throw std::runtime_error(package.error());
    auto values = s::parameter_values(*package, R"({"duration_ms":1600,"simulation_quality":1})");
    if (!values) throw std::runtime_error(values.error());
    s::Program program;
    std::string error;
    if (!program.initialize_window(std::move(*package), *values, error, eglGetProcAddress))
        throw std::runtime_error(error);
    exercise_workers(program, *values);
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Paper package workers: %s\n", error.what());
    return 1;
}

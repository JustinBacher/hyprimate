#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"

namespace s = hyprimate::shader;
using hyprimate::Box;

namespace {
    // Window is 240x160 inside a 640x480 canvas.
    constexpr unsigned WIN_W = 240, WIN_H = 160, CANVAS_W = 640, CANVAS_H = 480;
    constexpr unsigned WIN_X = 200, WIN_Y = 160;  // top-left, canvas pixels, top-first
    constexpr double DT = 1.0 / 60.0, DURATION = 1.0;
    constexpr std::uint64_t SEED_A = 0x5eed0001ULL, SEED_B = 0x5eed0002ULL;
    constexpr std::uint64_t TICK_LIMIT = 400;
    constexpr unsigned TOLERANCE = 3;
    constexpr unsigned WINDOW_PIXELS = WIN_W * WIN_H;
    constexpr unsigned MAX_MISMATCH = WINDOW_PIXELS / 500;  // 0.2%
    constexpr unsigned GROW_W = WIN_W + 40, GROW_H = WIN_H + 24;  // resized window

    using Pixels = std::vector<unsigned char>;

    unsigned gl_checks = 0;

    void require(bool ok, const std::string &message) {
        if (!ok) throw std::runtime_error(message);
    }
    void check_gl(const char *where) {
        const GLenum code = glGetError();
        require(code == GL_NO_ERROR,
            "GL error " + std::to_string(code) + " after " + std::string(where));
        ++gl_checks;
    }
    void put(double (&v)[4], Box b) {
        v[0] = b.x;
        v[1] = b.y;
        v[2] = b.w;
        v[3] = b.h;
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

    std::size_t canvas_index(unsigned x, unsigned y) {
        return (std::size_t(y) * CANVAS_W + x) * 4;
    }

    // Premultiplied RGBA source, window-sized.
    Pixels make_source() {
        Pixels image(std::size_t(WIN_W) * WIN_H * 4);
        for (unsigned y = 0; y < WIN_H; ++y)
            for (unsigned x = 0; x < WIN_W; ++x) {
                const unsigned i = (y * WIN_W + x) * 4;
                const unsigned alpha = 48 + (x * 7 + y * 11) % 208;
                const unsigned rgb[3] = {25 + x / 2, 20 + y / 2, 35 + (x + y) / 4};
                for (unsigned c = 0; c < 3; ++c)
                    image[i + c] = static_cast<unsigned char>(rgb[c] * alpha / 255);
                image[i + 3] = static_cast<unsigned char>(alpha);
            }
        return image;
    }

    Pixels readback(const s::Target &target) {
        Pixels data(std::size_t(CANVAS_W) * CANVAS_H * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glReadPixels(0, 0, CANVAS_W, CANVAS_H, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
        check_gl("readback");
        return data;
    }

    struct FrameStats {
        unsigned window_coverage = 0;  // window pixels with alpha > 0
        unsigned window_max_alpha = 0;  // inside the window
        unsigned canvas_max_alpha = 0;  // whole canvas
        unsigned flames_above = 0;  // r > 200 && r > 1.5 * b, above the window top
        unsigned mismatch = 0;  // window pixels differing from the source by > TOLERANCE
        std::uint64_t window_alpha = 0;  // summed inside the window
        unsigned green = 0;  // window pixels in pure green
    };

    FrameStats measure(const Pixels &p, const Pixels &source) {
        FrameStats f;
        for (unsigned y = 0; y < CANVAS_H; ++y)
            for (unsigned x = 0; x < CANVAS_W; ++x) {
                const std::size_t c = canvas_index(x, y);
                const unsigned alpha = p[c + 3];
                f.canvas_max_alpha = std::max(f.canvas_max_alpha, alpha);
                const bool inside =
                    x >= WIN_X && x < WIN_X + WIN_W && y >= WIN_Y && y < WIN_Y + WIN_H;
                if (inside) {
                    f.window_coverage += alpha > 0;
                    f.window_max_alpha = std::max(f.window_max_alpha, alpha);
                    f.window_alpha += alpha;
                    f.green += p[c + 1] > 60 && p[c] < 25 && p[c + 2] < 25;
                } else if (y < WIN_Y) {
                    const unsigned r = p[c], b = p[c + 2];
                    f.flames_above += r > 200 && 2 * r > 3 * b;  // r > 1.5 * b
                }
            }
        for (unsigned y = 0; y < WIN_H; ++y)
            for (unsigned x = 0; x < WIN_W; ++x) {
                const std::size_t c = canvas_index(WIN_X + x, WIN_Y + y);
                const std::size_t q = (std::size_t(y) * WIN_W + x) * 4;
                bool differs = false;
                for (unsigned ch = 0; ch < 4; ++ch)
                    differs |= std::abs(int(p[c + ch]) - int(source[q + ch])) > int(TOLERANCE);
                f.mismatch += differs;
            }
        return f;
    }

    struct Options {
        decltype(HyprimateWindowObservationV1{}.event) event = HyprimateOpen;
        decltype(HyprimateWindowObservationV1{}.previous_event) previous =
            HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        s::Event frame_event = s::Event::Open;
        std::uint64_t seed = SEED_A;
        std::uint64_t first = 1, last = TICK_LIMIT;
        std::uint64_t stop_at = 0;  // stop after this tick when nonzero
        std::uint64_t replay_at = 0;  // tick re-rendered with WindowDrawMode::Replay
        std::uint64_t sample_tick = 0;  // tick whose canvas is kept in Run::sample
        std::uint64_t grow_at = 0;  // from this tick the window is 40x24 px larger
        bool dying = false, movement = false, slide = false;
    };

    struct Run {
        std::vector<FrameStats> stats;
        Pixels sample;
        std::uint64_t complete = 0;
        bool replay_checked = false, replay_identical = false;
        std::uint64_t replay_passes = 0;
    };

    // Capture slides +0.5 px every 12 ticks when enabled.
    Box capture_at(const Options &o, std::uint64_t tick) {
        const double dx = o.slide ? 0.5 * double((tick - 1) / 12) : 0.0;
        if (o.grow_at != 0 && tick >= o.grow_at)
            return Box{double(WIN_X) + dx, double(WIN_Y), double(GROW_W), double(GROW_H)};
        return Box{double(WIN_X) + dx, double(WIN_Y), double(WIN_W), double(WIN_H)};
    }

    HyprimateWindowObservationV1 observation(
        std::uint64_t tick, const Options &o, const Box &capture) {
        HyprimateWindowObservationV1 w{};
        w.tick = tick;
        w.acquisition_seed = o.seed + 1;
        w.event_seed = o.seed;
        w.event = o.event;
        w.previous_event = o.previous;
        w.phase = HyprimateWindowObserve;
        w.flags = HyprimateWindowOpenEnabled | HyprimateWindowWorkspaceVisible;
        if (tick == o.first) w.flags |= HyprimateWindowEventEntry;
        if (tick == o.first && o.previous != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT)
            w.flags |= HyprimateWindowRetainedEventEntry;
        if (o.dying) w.flags |= HyprimateWindowDying;
        if (o.movement) w.flags |= HyprimateWindowMovementEnabled;
        w.delta_s = DT;
        w.event_elapsed_s = double(tick - o.first + 1) * DT;
        w.requested_duration_s = DURATION;
        w.scale = 1;
        put(w.body, capture);
        put(w.capture, capture);
        put(w.goal_body, capture);
        put(w.rest_capture, capture);
        put(w.screen, Box{0.0, 0.0, double(CANVAS_W), double(CANVAS_H)});
        put(w.work_area, Box{0.0, 0.0, double(CANVAS_W), double(CANVAS_H)});
        return w;
    }

    s::Frame frame_for(std::uint64_t tick, const Options &o, bool grow = false) {
        return s::Frame{.tick = tick,
            .seed = o.seed,
            .event = o.frame_event,
            .elapsed = static_cast<float>(double(tick - o.first + 1) * DT),
            .duration = static_cast<float>(DURATION),
            .width = static_cast<float>(grow ? GROW_W : WIN_W),
            .height = static_cast<float>(grow ? GROW_H : WIN_H),
            .scale = 1};
    }

    // Observe -> project -> Owner render per tick, measuring the canvas after each draw.
    Run drive(s::Instance &instance,
        const s::Values &values,
        const s::Source &source,
        const s::Target &target,
        const Pixels &source_pixels,
        const Options &o) {
        std::string error;
        Run run;
        GLuint grow_src = 0;
        s::Source grow_source{};
        s::Target grow_target{};
        if (o.grow_at != 0) {
            Pixels grey(std::size_t(GROW_W) * GROW_H * 4);
            for (std::size_t i = 0; i < grey.size(); i += 4) {
                grey[i] = grey[i + 1] = grey[i + 2] = grey[i + 3] = 255;
            }
            grow_src = texture(GROW_W, GROW_H, grey.data());
            grow_source = s::Source{grow_src, GROW_W, GROW_H};
            grow_target = target;
            grow_target.domain = {-float(WIN_X) / GROW_W,
                -float(WIN_Y) / GROW_H,
                float(CANVAS_W) / GROW_W,
                float(CANVAS_H) / GROW_H};
        }
        for (std::uint64_t tick = o.first; tick <= o.last; ++tick) {
            const bool grow = o.grow_at != 0 && tick >= o.grow_at;
            const s::Source &r_source = grow ? grow_source : source;
            const s::Target &r_target = grow ? grow_target : target;
            if (o.stop_at != 0 && tick > o.stop_at) break;
            auto wire = observation(tick, o, capture_at(o, tick));
            HyprimateWindowStepResultV1 step{};
            require(instance.observe_window(wire, values, step, error),
                "observe tick " + std::to_string(tick) + ": " + error);
            require((wire.event == HyprimateOpen && (wire.flags & HyprimateWindowEventEntry)
                            ? step.action != HyprimateWindowActionNone
                            : step.action == HyprimateWindowActionNone),
                "unexpected body action at tick " + std::to_string(tick));
            if (step.status == HyprimateWindowComplete) {
                run.complete = tick;
                break;
            }
            require(step.status == HyprimateWindowDraw,
                "tick " + std::to_string(tick) + " neither drew nor completed");
            wire.phase = HyprimateWindowProject;
            wire.delta_s = 0;
            require(instance.project_window(wire, frame_for(tick, o, grow), error),
                "project tick " + std::to_string(tick) + ": " + error);
            require(
                instance.render_window(r_source, r_target, s::WindowDrawMode::Owner, tick, error),
                "render tick " + std::to_string(tick) + ": " + error);
            check_gl("owner render");
            const Pixels canvas = readback(r_target);
            run.stats.push_back(measure(canvas, source_pixels));
            if (tick == o.sample_tick) run.sample = canvas;
            if (tick == o.replay_at) {
                const auto before = instance.statistics().update_passes;
                require(instance.render_window(
                            r_source, r_target, s::WindowDrawMode::Replay, tick, error),
                    "replay tick " + std::to_string(tick) + ": " + error);
                check_gl("replay render");
                run.replay_identical = readback(r_target) == canvas;
                run.replay_passes = instance.statistics().update_passes - before;
                run.replay_checked = true;
            }
        }
        if (grow_src != 0) glDeleteTextures(1, &grow_src);
        return run;
    }
}  // namespace

int main(int argc, char *const *argv) try {
    const bool es30 = argc == 3 && std::string_view(argv[2]) == "--require-es30";
    if ((argc != 2 && !es30) || (argc == 3 && !es30)) {
        std::fprintf(stderr, "usage: %s manifest.json [--require-es30]\n", argv[0]);
        return 2;
    }
    const gl_harness::CContext context(CANVAS_W, CANVAS_H);
    if (!context.valid()) {
        std::fprintf(stderr, "SKIP: no GLES context\n");
        return 77;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (es30 && (major != 3 || minor != 0)) {
        std::fprintf(stderr, "SKIP: test requires an actual GLES 3.0 context\n");
        return 77;
    }

    auto package = s::load_package(argv[1]);
    require(bool(package), package ? "" : package.error());
    require(package->supports(s::Event::Open) && package->supports(s::Event::Close) &&
                package->supports(s::Event::Move),
        "Open/Close/Move events missing");
    require(package->window_lifecycle.has_value(), "window lifecycle missing");
    auto defaults = s::parameter_values(*package);
    require(bool(defaults), defaults ? "" : defaults.error());
    s::Program program;
    std::string error;
    require(
        program.initialize_window(std::move(*package), *defaults, error, eglGetProcAddress), error);
    const s::Values values = *defaults;

    const Pixels image = make_source();
    const GLuint src = texture(WIN_W, WIN_H, image.data());
    const GLuint color = texture(CANVAS_W, CANVAS_H);
    const GLuint fbo = framebuffer(color);
    const s::Source source{src, WIN_W, WIN_H};
    s::Target target{fbo, color, CANVAS_W, CANVAS_H};
    // The canvas expressed in window units, per axis.
    target.domain = {-float(WIN_X) / WIN_W,
        -float(WIN_Y) / WIN_H,
        float(CANVAS_W) / WIN_W,
        float(CANVAS_H) / WIN_H};
    target.clear_before_render = true;
    target.private_output =
        s::PrivateOutput{CANVAS_W, CANVAS_H, std::uint64_t(CANVAS_W) * CANVAS_H * 4};

    // Each lifecycle gets a fresh Instance at the window size, as in the sibling test.
    const auto fresh = [&]() {
        auto instance = std::make_unique<s::Instance>();
        require(instance->initialize(program, WIN_W, WIN_H, error), "initialize: " + error);
        return instance;
    };

    // (1)(2)(3 Open)(6 sample): Open from transparent to the source.
    Options open_a;
    open_a.sample_tick = 20;
    auto open_instance = fresh();
    const Run open = drive(*open_instance, values, source, target, image, open_a);
    require(open.complete != 0, "Open did not complete");

    // (3 Close)(4): Close from the source to transparent.
    Options close_o;
    close_o.event = HyprimateClose;
    close_o.frame_event = s::Event::Close;
    close_o.dying = true;
    auto close_instance = fresh();
    const Run closed = drive(*close_instance, values, source, target, image, close_o);

    // (5): Open interrupted by Close at 40% of DURATION, on the same instance.
    auto interrupt_instance = fresh();
    Options interrupt_open;
    interrupt_open.stop_at = static_cast<std::uint64_t>(0.4 * DURATION / DT + 0.5);
    const Run partial = drive(*interrupt_instance, values, source, target, image, interrupt_open);
    require(partial.complete == 0, "Open completed before the 40% interrupt");
    Options interrupt_close;
    interrupt_close.event = HyprimateClose;
    interrupt_close.previous = HyprimateOpen;
    interrupt_close.frame_event = s::Event::Close;
    interrupt_close.dying = true;
    interrupt_close.first = interrupt_open.stop_at + 1;
    const Run interrupted =
        drive(*interrupt_instance, values, source, target, image, interrupt_close);

    // (6): second Open with a different event seed.
    Options open_b;
    open_b.seed = SEED_B;
    open_b.sample_tick = 20;
    auto seed_instance = fresh();
    const Run seeded = drive(*seed_instance, values, source, target, image, open_b);

    // (7): replay of the committed tick 30.
    Options replay_o;
    replay_o.replay_at = 30;
    auto replay_instance = fresh();
    const Run replay = drive(*replay_instance, values, source, target, image, replay_o);

    // (8): sliding Open with half-pixel capture motion.
    Options slide_o;
    slide_o.slide = true;
    auto slide_instance = fresh();
    const Run slid = drive(*slide_instance, values, source, target, image, slide_o);

    // (9): Move with no motion, a single tick.
    Options move_o;
    move_o.event = HyprimateMove;
    move_o.frame_event = s::Event::Move;
    move_o.movement = true;
    move_o.last = 1;
    auto moving = fresh();
    auto move_wire = observation(1, move_o, capture_at(move_o, 1));
    HyprimateWindowStepResultV1 move_step{};
    require(moving->observe_window(move_wire, values, move_step, error), "move observe: " + error);
    require(move_step.status == HyprimateWindowDraw, "Move without motion did not draw");
    move_wire.phase = HyprimateWindowProject;
    move_wire.delta_s = 0;
    require(
        moving->project_window(move_wire, frame_for(1, move_o), error), "move project: " + error);
    require(moving->render_window(source, target, s::WindowDrawMode::Owner, 1, error),
        "move render: " + error);
    check_gl("move render");
    const FrameStats move_stats = measure(readback(target), image);

    // (11): Open that survives a 40x24 px window resize at tick 20.
    Options grow_o;
    grow_o.grow_at = 20;
    auto grown_instance = fresh();
    const Run grown = drive(*grown_instance, values, source, target, image, grow_o);

    // (12): Close with green char, then with the char hidden.
    s::Values char_values = values;
    const auto parameter_index = [&](std::string_view name) {
        const auto &parameters = program.package().parameters;
        const auto found = std::ranges::find(parameters, name, &s::Parameter::name);
        require(found != parameters.end(), "missing parameter " + std::string(name));
        return std::size_t(found - parameters.begin());
    };
    char_values[parameter_index("char_color")].numbers = {0.F, 1.F, 0.F, 1.F};
    auto green_instance = fresh();
    const Run green = drive(*green_instance, char_values, source, target, image, close_o);
    char_values[parameter_index("char_opacity")].numbers[0] = 0;
    auto hidden_instance = fresh();
    const Run hidden = drive(*hidden_instance, char_values, source, target, image, close_o);

    // (13): Open and Close with small and large fire.
    const auto plume = [&](const Options &o, float size) {
        s::Values sized = values;
        sized[parameter_index("fire_size")].numbers[0] = size;
        auto instance = fresh();
        const Run run = drive(*instance, sized, source, target, image, o);
        require(run.complete != 0, "(13) sized fire did not complete");
        unsigned flames = 0;
        for (const auto &f : run.stats) flames += f.flames_above;
        return flames;
    };
    const std::array<unsigned, 2> open_plumes{plume(open_a, .4F), plume(open_a, 2.5F)};
    const std::array<unsigned, 2> close_plumes{plume(close_o, .4F), plume(close_o, 2.5F)};

    // ---- Checks and one evidence line per scenario ----
    const auto &o_first = open.stats.front();
    const auto &o_mid = open.stats[open.stats.size() / 2];
    const auto &o_last = open.stats.back();

    // (1)
    require(o_first.window_max_alpha <= TOLERANCE, "(1) Open did not start transparent");
    require(o_last.mismatch <= MAX_MISMATCH,
        "(1) Open end differs from source: " + std::to_string(o_last.mismatch) + " pixels");
    std::printf(
        "(1) PASS Open transparent->source: complete_tick=%llu start_window_max_alpha=%u "
        "end_mismatch=%u/%u (allowed %u)\n",
        static_cast<unsigned long long>(open.complete),
        o_first.window_max_alpha,
        o_last.mismatch,
        WINDOW_PIXELS,
        MAX_MISMATCH);

    // (2)
    require(o_first.window_coverage < o_last.window_coverage, "(2) coverage did not grow");
    std::printf(
        "(2) PASS Open coverage grows: first=%u mid=%u last=%u window pixels with alpha>0\n",
        o_first.window_coverage,
        o_mid.window_coverage,
        o_last.window_coverage);

    // (3)
    unsigned flames_open = 0, flames_close = 0;
    for (const auto &f : open.stats) flames_open += f.flames_above;
    for (const auto &f : closed.stats) flames_close += f.flames_above;
    require(flames_open > 0, "(3) no flame pixels above the window during Open");
    require(flames_close > 0, "(3) no flame pixels above the window during Close");
    std::printf("(3) PASS flame pixels above window top: Open=%u Close=%u (summed over frames)\n",
        flames_open,
        flames_close);

    // (4)
    require(closed.complete != 0, "(4) Close did not complete");
    require(closed.stats.front().mismatch <= MAX_MISMATCH,
        "(4) Close did not start from source: " + std::to_string(closed.stats.front().mismatch) +
            " pixels");
    require(closed.stats.back().canvas_max_alpha <= TOLERANCE, "(4) Close did not end transparent");
    std::printf(
        "(4) PASS Close source->transparent: complete_tick=%llu start_mismatch=%u/%u "
        "end_canvas_max_alpha=%u\n",
        static_cast<unsigned long long>(closed.complete),
        closed.stats.front().mismatch,
        WINDOW_PIXELS,
        closed.stats.back().canvas_max_alpha);

    // (5)
    require(interrupted.complete != 0, "(5) interrupting Close did not complete");
    require(interrupted.stats.back().canvas_max_alpha <= TOLERANCE,
        "(5) interrupted Close did not end transparent");
    std::printf(
        "(5) PASS Open interrupted at 40%% (tick %llu) by Close: complete_tick=%llu "
        "end_canvas_max_alpha=%u\n",
        static_cast<unsigned long long>(interrupt_open.stop_at),
        static_cast<unsigned long long>(interrupted.complete),
        interrupted.stats.back().canvas_max_alpha);

    // (6)
    require(!open.sample.empty() && open.sample.size() == seeded.sample.size(),
        "(6) mid frame missing");
    std::size_t seed_diff = 0;
    for (std::size_t i = 0; i < open.sample.size(); i += 4)
        for (unsigned c = 0; c < 4; ++c)
            if (open.sample[i + c] != seeded.sample[i + c]) {
                ++seed_diff;
                break;
            }
    require(seed_diff > 0, "(6) different event seeds gave identical mid frames");
    std::printf("(6) PASS event seeds differ at tick %llu: %zu differing canvas pixels\n",
        static_cast<unsigned long long>(open_a.sample_tick),
        seed_diff);

    // (7)
    require(replay.replay_checked, "(7) replay was not exercised");
    require(replay.replay_identical, "(7) Replay pixels differ from committed Owner pixels");
    require(replay.replay_passes == 0, "(7) Replay advanced statistics().update_passes");
    std::printf("(7) PASS Replay tick %llu identical; update_passes delta=%llu\n",
        static_cast<unsigned long long>(replay_o.replay_at),
        static_cast<unsigned long long>(replay.replay_passes));

    // (8)
    require(slid.complete != 0, "(8) sliding Open did not complete");
    std::printf(
        "(8) PASS sliding Open with half-pixel capture motion: complete_tick=%llu "
        "max_shift=%.1fpx\n",
        static_cast<unsigned long long>(slid.complete),
        0.5 * double((slid.complete - 1) / 12));

    // (9)
    require(move_step.status == HyprimateWindowDraw, "(9) Move status");
    require(move_stats.mismatch <= MAX_MISMATCH,
        "(9) Move without motion changed the source: " + std::to_string(move_stats.mismatch) +
            " pixels");
    std::printf("(9) PASS Move without motion returns source: mismatch=%u/%u (allowed %u)\n",
        move_stats.mismatch,
        WINDOW_PIXELS,
        MAX_MISMATCH);

    // (10)
    require(gl_checks > 0, "(10) no GL checks ran");
    std::printf("(10) PASS no GL error: %u frame and readback checks, 0 errors\n", gl_checks);

    // (11)
    require(grown.complete != 0, "(11) Open did not survive a window resize");
    std::printf("(11) PASS Open survived a 40x24 px resize at tick %llu: complete_tick=%llu\n",
        static_cast<unsigned long long>(grow_o.grow_at),
        static_cast<unsigned long long>(grown.complete));

    // (12)
    const auto total = [](const Run &run) {
        std::pair<std::uint64_t, std::uint64_t> sum{};
        for (const auto &f : run.stats) {
            sum.first += f.green;
            sum.second += f.window_alpha;
        }
        return sum;
    };
    const auto [default_green, default_alpha] = total(closed);
    const auto [tinted_green, tinted_alpha] = total(green);
    const auto [hidden_green, hidden_alpha] = total(hidden);
    const std::string char_counts =
        "green default=" + std::to_string(default_green) +
        " tinted=" + std::to_string(tinted_green) + " hidden=" + std::to_string(hidden_green) +
        "; alpha default=" + std::to_string(default_alpha) +
        " tinted=" + std::to_string(tinted_alpha) + " hidden=" + std::to_string(hidden_alpha);
    require(default_green == 0 && tinted_green > 1000 && hidden_green == 0 &&
                tinted_alpha == default_alpha && hidden_alpha < default_alpha,
        "(12) char: " + char_counts);
    std::printf("(12) PASS char color and opacity on Close: %s\n", char_counts.c_str());

    // (13)
    require(open_plumes[0] < flames_open && flames_open < open_plumes[1] &&
                close_plumes[0] < flames_close && flames_close < close_plumes[1],
        "(13) fire size does not set the plume");
    std::printf(
        "(13) PASS flame pixels above the window at size .4, 1, 2.5: Open=%u %u %u Close=%u %u "
        "%u\n",
        open_plumes[0],
        flames_open,
        open_plumes[1],
        close_plumes[0],
        flames_close,
        close_plumes[1]);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &color);
    glDeleteTextures(1, &src);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Burn window replay: %s\n", e.what());
    return 1;
}

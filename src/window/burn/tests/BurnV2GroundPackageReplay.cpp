#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "../../../../effects/burn-v2/ground_record.hpp"
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"

namespace s = hyprimate::shader;
using namespace hyprimate;
namespace {
    constexpr int SW = 1280, SH = 720;
    constexpr std::uint32_t REGULAR_SCOPE = 11;
    constexpr double FRAME = 1.0 / 60;
    constexpr int SAMPLES = 60;  // one 500 px drag over one second

    struct Rect {
        int x0, y0, x1, y1;  // top-left origin, half-open
    };
    constexpr Rect FULL{0, 0, SW, SH};
    // Swept band of the drag below: window 300..700 moved to 800..1200, y 200..500.
    constexpr Rect STRIP_LEFT{300, 200, 800, 500};  // vacated by the first window
    constexpr Rect ABOVE_BAND{300, 0, 1200, 200};  // rising flames above the band

    void require(bool v, const std::string &m) {
        if (!v) throw std::runtime_error(m);
    }

    void evidence(const char *name, const std::string &values) {
        std::printf("[PASS] %s: %s\n", name, values.c_str());
    }

    void check_gl(const std::string &where) {
        const GLenum e = glGetError();
        require(e == GL_NO_ERROR, "GL error " + std::to_string(e) + " at " + where);
    }

    void box(float *v, Box b) {
        v[0] = float(b.x);
        v[1] = float(b.y);
        v[2] = float(b.w);
        v[3] = float(b.h);
    }

    BurnV2GroundRecord record(unsigned event, Box from, Box to, float progress, unsigned seed) {
        BurnV2GroundRecord r{};
        r.event = event;
        r.seed_lo = seed;
        r.flags = HyprimateWindowWorkspaceVisible | HyprimateWindowMovementEnabled;
        box(r.capture, to);
        box(r.from_capture, from);
        box(r.to_capture, to);
        r.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                         (event == HyprimateResize ? HyprimateWindowResized : 0);
        r.progress = progress;
        r.sample_s = float(FRAME);
        r.elapsed_s = float(FRAME);
        r.variation = .7F;
        r.front_width = .055F;
        r.fragment_density = .55F;
        r.smoke_density = .22F;
        r.ember_density = .65F;
        r.wind_strength = 100;
        r.gravity_strength = 300;

        r.char_opacity = 1.F;
        r.fire_size = 1.F;
        return r;
    }

    GLuint make_wallpaper() {
        std::vector<unsigned char> px(std::size_t(SW) * SH * 4);
        for (unsigned y = 0; y < unsigned(SH); ++y)
            for (unsigned x = 0; x < unsigned(SW); ++x) {
                const auto i = (std::size_t(y) * SW + x) * 4;
                px[i] = static_cast<unsigned char>(x * 255 / (SW - 1));
                px[i + 1] = static_cast<unsigned char>(y * 255 / (SH - 1));
                px[i + 2] = static_cast<unsigned char>((x + y) * 255 / (SW + SH - 2));
                px[i + 3] = 255;
            }
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SW, SH, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        return id;
    }

    // One consumer on the POST_WALLPAPER visual declaration, one output, one scope.
    class Stage {
      public:
        struct Peak {
            std::size_t strip = 0, flames = 0, outside = 0;
        };

        Stage(s::Program &program,
            GLuint framebuffer,
            GLuint texture,
            GLuint wallpaper,
            unsigned seed)
            : output{{0.0, 0.0, double(SW), double(SH)}, 1, REGULAR_SCOPE, 0, seed},
              fbo(framebuffer) {
            require(consumer.initialize_continuation(program, 0, SW, SH, error),
                "consumer initialization: " + error);
            target.framebuffer = framebuffer;
            target.texture = texture;
            target.width = unsigned(SW);
            target.height = unsigned(SH);
            target.clear_before_render = true;
            env.original = wallpaper;
            env.output_size = {float(SW), float(SH)};
            env.output_origin = {0.F, 0.F};
            env.output_rect = {0.F, 0.F, 1.F, 1.F};
            env.original_uv = {0.F, 0.F, 1.F, 1.F};
        }

        s::Instance consumer;
        HyprimateContinuationOutputV1 output;
        std::string error;
        double time = 0;
        float fire_distance = 0, fire_size = 1;  // For sweep().
        std::uint64_t tick = 0;
        std::vector<HyprimateContinuationNoticeV1> notices;  // Sent with the next tick only.

        // Returns false when the runtime rejects the tick; `error` names the reason.
        bool advance(const std::vector<BurnV2GroundRecord> &batch,
            double dt,
            HyprimateContinuationFrameResultV1 &result) {
            time += dt;
            ++tick;
            std::vector<s::ContinuationInput> inputs;
            inputs.reserve(batch.size());
            for (const auto &r : batch)
                inputs.push_back({std::uint64_t(r.seed_lo),
                    r.progress,
                    output.regular_scope,
                    std::as_bytes(std::span(&r, 1))});
            const HyprimateContinuationScreenV1 frame{
                tick, time, dt, unsigned(SW), unsigned(SH), {0, 0}};
            std::array<HyprimateContinuationDrawV1, 2> draws{};
            result = {};
            const bool updated = consumer.update_continuation(frame,
                output,
                inputs,
                target,
                result,
                draws,
                error,
                std::span<const HyprimateContinuationNoticeV1>(notices));
            notices.clear();
            if (!updated) return false;
            require(result.draw_count <= 1, "draw count " + std::to_string(result.draw_count));
            paint(result);
            require(consumer.accept_continuation(tick), "candidate acceptance");
            check_gl("tick " + std::to_string(tick));
            return true;
        }

        HyprimateContinuationFrameResultV1 step(
            const std::vector<BurnV2GroundRecord> &batch, double dt) {
            HyprimateContinuationFrameResultV1 result{};
            require(advance(batch, dt, result), "update: " + error);
            return result;
        }

        // Sweeps one window right by dx over one second, one record per 1/60 s sample.
        Peak sweep(unsigned seed, Box box, double dx) {
            Peak peak;
            for (int i = 0; i < SAMPLES; ++i) {
                Box a = box, b = box;
                a.x = box.x + dx * i / SAMPLES;
                b.x = box.x + dx * (i + 1) / SAMPLES;
                auto r = record(HyprimateMove, a, b, 1.F, seed);
                r.fire_distance = fire_distance;
                r.fire_size = fire_size;
                const auto result = step({r}, FRAME);
                const int fx0 = std::clamp(int(result.footprint[0]), 0, SW);
                const int fx1 = std::clamp(int(result.footprint[0] + result.footprint[2]), 0, SW);
                const int fy0 = std::clamp(int(result.footprint[1]), 0, SH);
                const int fy1 = std::clamp(int(result.footprint[1] + result.footprint[3]), 0, SH);
                std::size_t outside = 0;
                for (int y = 0; y < SH; ++y)
                    for (int x = 0; x < SW; ++x)
                        if ((x < fx0 || x >= fx1 || y < fy0 || y >= fy1) && at(x, y, 3) > 8)
                            ++outside;
                peak.strip = std::max(peak.strip, painted(STRIP_LEFT));
                peak.flames = std::max(peak.flames, flames(ABOVE_BAND));
                peak.outside = std::max(peak.outside, outside);
            }
            return peak;
        }

        std::size_t painted(Rect r) const {
            return count(r, [&](int x, int y) { return at(x, y, 3) > 8; });
        }

        std::size_t flames(Rect r) const {
            return count(r, [&](int x, int y) {
                return at(x, y, 3) > 8 && at(x, y, 0) > 1.35F * at(x, y, 1) &&
                       at(x, y, 1) > 1.15F * at(x, y, 2);
            });
        }

        // Glowing in the default orange. Brown paper is duller: its red leads blue by less than 90.
        std::size_t warm(Rect r) const {
            return count(r, [&](int x, int y) {
                return at(x, y, 3) > 8 && at(x, y, 0) > 180 && at(x, y, 0) > at(x, y, 2) + 110;
            });
        }

        // Pure green, which neither the wallpaper, the paper nor the default fire contains.
        std::size_t green(Rect r) const {
            return count(r, [&](int x, int y) {
                return at(x, y, 3) > 8 && at(x, y, 1) > 60 && at(x, y, 0) < 25 && at(x, y, 2) < 25;
            });
        }

        // Burnt sheet: opaque and dark.
        std::size_t charred(Rect r) const {
            return count(r, [&](int x, int y) {
                return at(x, y, 3) > 200 && at(x, y, 0) < 60 && at(x, y, 1) < 60 &&
                       at(x, y, 2) < 60;
            });
        }

      private:
        s::Target target;
        s::EnvironmentInputs env;
        GLuint fbo = 0;
        std::vector<unsigned char> pixels;  // empty when the tick drew nothing

        // y is top-first; GL rows are bottom-first.
        unsigned char at(int x, int y, int c) const {
            if (pixels.empty()) return 0;
            return pixels[(std::size_t(SH - 1 - y) * SW + std::size_t(x)) * 4 + std::size_t(c)];
        }

        template <class P>
        std::size_t count(Rect r, P pred) const {
            r.x0 = std::clamp(r.x0, 0, SW);
            r.x1 = std::clamp(r.x1, 0, SW);
            r.y0 = std::clamp(r.y0, 0, SH);
            r.y1 = std::clamp(r.y1, 0, SH);
            std::size_t n = 0;
            for (int y = r.y0; y < r.y1; ++y)
                for (int x = r.x0; x < r.x1; ++x) n += pred(x, y) ? 1U : 0U;
            return n;
        }

        void paint(const HyprimateContinuationFrameResultV1 &result) {
            pixels.clear();
            if (!result.draw_count) return;
            require(consumer.render_continuation(0, target, &env, error), "draw: " + error);
            pixels.resize(std::size_t(SW) * SH * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glReadPixels(0, 0, SW, SH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
    };
}  // namespace

int main(int argc, char *const *argv) try {
    const bool es30 = argc == 3 && std::string_view(argv[2]) == "--require-es30";
    if (argc != 2 && !es30) return 2;
    const gl_harness::CContext context(SW, SH);
    if (!context.valid()) return 77;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (es30 && (major != 3 || minor != 0)) return 77;
    auto package = s::load_package(argv[1]);
    require(bool(package), package ? "" : package.error());
    auto values = s::parameter_values(*package);
    require(bool(values), "parameter bank");
    s::Program program;
    std::string error;
    require(
        program.initialize_window(std::move(*package), *values, error, eglGetProcAddress), error);

    GLuint texture = 0, fbo = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SW, SH);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");
    const GLuint wallpaper = make_wallpaper();

    const Box window{300, 200, 400, 300};

    // (1) Nothing is painted before motion.
    {
        Stage stage(program, fbo, texture, wallpaper, 1);
        for (int i = 0; i < 10; ++i) stage.step({}, FRAME);
        const auto painted = stage.painted(FULL);
        require(painted == 0,
            "nothing-before-motion: " + std::to_string(painted) + " pixels painted before motion");
        evidence("(1) nothing-before-motion", "painted=0 over 10 idle frames before any record");
    }

    // (2) Uncovered area shows paint and flames rising above the swept band.
    // (3) Area outside the footprint stays alpha 0 on every frame of the drag.
    // (4) Everything is gone and status Complete within 6 s after the drag.
    {
        Stage stage(program, fbo, texture, wallpaper, 2);
        const auto peak = stage.sweep(2, window, 500);
        const double drag_end = stage.time;
        require(peak.strip > 0,
            "trail-after-motion: no paint in the vacated strip, peak=" +
                std::to_string(peak.strip));
        require(peak.flames > 0,
            "trail-after-motion: no flames above the swept band, peak=" +
                std::to_string(peak.flames));
        evidence("(2) trail-after-motion",
            "peak vacated-strip painted=" + std::to_string(peak.strip) +
                " peak flames above band=" + std::to_string(peak.flames));
        require(peak.outside == 0,
            "outside-footprint-clear: " + std::to_string(peak.outside) +
                " painted pixels outside footprint, peak");
        evidence("(3) outside-footprint-clear",
            "peak painted outside returned footprint=" + std::to_string(peak.outside));

        bool complete = false;
        std::size_t idle_frames = 0;
        while (!complete) {
            const auto result = stage.step({}, FRAME);
            ++idle_frames;
            complete = result.status == HyprimateContinuationComplete;
            require(complete || stage.time - drag_end <= 6.0,
                "healed-complete: status not Complete within 6 s after the drag");
        }
        const double elapsed = stage.time - drag_end;
        const auto left = stage.painted(FULL);
        require(left == 0,
            "healed-complete: " + std::to_string(left) + " pixels still painted at Complete");
        evidence("(4) healed-complete",
            "status Complete after " + std::to_string(elapsed) + " s (limit 6 s), painted=0");
    }

    // (5) Two windows sweeping at the same time both leave a trail.
    {
        Stage stage(program, fbo, texture, wallpaper, 5);
        const Box upper{300, 100, 400, 150}, lower{300, 450, 400, 150};
        const Rect upper_strip{300, 100, 800, 250}, lower_strip{300, 450, 800, 600};
        std::size_t upper_peak = 0, lower_peak = 0;
        for (int i = 0; i < SAMPLES; ++i) {
            Box ua = upper, ub = upper, la = lower, lb = lower;
            ua.x = upper.x + 500.0 * i / SAMPLES;
            ub.x = upper.x + 500.0 * (i + 1) / SAMPLES;
            la.x = lower.x + 500.0 * i / SAMPLES;
            lb.x = lower.x + 500.0 * (i + 1) / SAMPLES;
            stage.step(
                {record(HyprimateMove, ua, ub, 1.F, 501), record(HyprimateMove, la, lb, 1.F, 502)},
                FRAME);
            upper_peak = std::max(upper_peak, stage.painted(upper_strip));
            lower_peak = std::max(lower_peak, stage.painted(lower_strip));
        }
        require(upper_peak > 0 && lower_peak > 0,
            "two-windows-trail: upper=" + std::to_string(upper_peak) +
                " lower=" + std::to_string(lower_peak));
        evidence("(5) two-windows-trail",
            "peak vacated painted upper=" + std::to_string(upper_peak) +
                " lower=" + std::to_string(lower_peak));
    }

    // (6) A scope change is rejected by the runtime's output-facts preflight:
    // update_continuation returns false with error "invalid continuation output facts"
    // and the tick is not admitted.
    {
        Stage stage(program, fbo, texture, wallpaper, 6);
        stage.step({record(HyprimateMove, window, window, 1.F, 6)}, FRAME);
        stage.output.regular_scope = REGULAR_SCOPE + 1;
        HyprimateContinuationFrameResultV1 result{};
        const bool accepted = stage.advance({}, FRAME, result);
        require(!accepted, "scope-change: runtime admitted a changed regular scope");
        require(stage.error.find("invalid continuation output facts") != std::string::npos,
            "scope-change: unexpected rejection reason: " + stage.error);
        evidence("(6) scope-change-rejected",
            "update_continuation returned false, error=\"" + stage.error + "\"");
    }

    // (7) A resize that shrinks the window leaves a trail on the retreating edge.
    {
        Stage stage(program, fbo, texture, wallpaper, 7);
        const Box start{400, 200, 400, 300};
        const Rect retreat{600, 200, 800, 500};
        std::size_t peak = 0;
        for (int i = 0; i < SAMPLES; ++i) {
            Box a = start, b = start;
            a.w = start.w - 200.0 * i / SAMPLES;
            b.w = start.w - 200.0 * (i + 1) / SAMPLES;
            stage.step({record(HyprimateResize, a, b, 1.F, 7)}, FRAME);
            peak = std::max(peak, stage.painted(retreat));
        }
        require(peak > 0,
            "shrink-trail: no paint on the retreating edge, peak=" + std::to_string(peak));
        evidence("(7) shrink-trail",
            "peak painted on retreating edge x=600..800=" + std::to_string(peak));
    }

    // (8) An interrupted window sends a notice. The trail must take it and keep burning.
    {
        Stage stage(program, fbo, texture, wallpaper, 8);
        stage.sweep(8, window, 500);
        stage.notices = {HyprimateContinuationNoticeV1{
            8, 1, 8, REGULAR_SCOPE, HyprimateContinuationInterrupted, 1, 0}};
        stage.step({}, FRAME);
        const auto painted = stage.painted(STRIP_LEFT);
        require(painted > 0, "notice-accepted: the trail vanished after an interrupted notice");
        evidence("(8) notice-accepted", "painted=" + std::to_string(painted));
    }

    // (9) A window as large as the output, thrown across it and back every tick, stays
    // within the guest's fuel and keeps its trail.
    {
        Stage stage(program, fbo, texture, wallpaper, 9);
        const Box left{-double(SW) / 2, 0, double(SW), double(SH)};
        const Box right{double(SW) / 2, 0, double(SW), double(SH)};
        for (int i = 0; i < 40; ++i)
            stage.step(
                {record(HyprimateMove, i % 2 ? right : left, i % 2 ? left : right, 1.F, 9)}, FRAME);
        const auto painted = stage.painted(FULL);
        require(painted > 0, "large-sweeps: no trail after repeated full-output sweeps");
        evidence("(9) large-sweeps", "painted=" + std::to_string(painted));
    }

    // (10) The area below a window that came to rest stays clear while its trail burns.
    {
        Stage stage(program, fbo, texture, wallpaper, 10);
        stage.sweep(10, window, 500);
        const Rect covered{int(window.x) + 516,
            int(window.y) + 16,
            int(window.x + window.w) + 484,
            int(window.y + window.h) - 16};
        std::size_t below = 0, trail_peak = 0;
        for (int i = 0; i < 60; ++i) {
            stage.step({}, FRAME);
            if (i >= 13) below = std::max(below, stage.painted(covered));
            trail_peak = std::max(trail_peak, stage.painted(STRIP_LEFT));
        }
        require(trail_peak > 0, "resting-window: the trail beside the window is gone");
        require(below == 0,
            "resting-window: " + std::to_string(below) + " pixels painted below the window");
        evidence(
            "(10) resting-window", "painted below=0 trail beside=" + std::to_string(trail_peak));
    }

    // (11) With fire_color set, no glow keeps the default orange.
    {
        std::array<std::size_t, 2> warm{};
        for (int tinted = 0; tinted < 2; ++tinted) {
            Stage stage(program, fbo, texture, wallpaper, 11);
            for (int i = 0; i < 90; ++i) {
                Box a = window, b = window;
                a.x += 500.0 * std::min(i, SAMPLES) / SAMPLES;
                b.x += 500.0 * std::min(i + 1, SAMPLES) / SAMPLES;
                auto r = record(HyprimateMove, a, b, 1.F, 11);
                if (tinted) r.fire_color = {0.F, .533F, 1.F, 1.F};
                stage.step(i < SAMPLES ? std::vector{r} : std::vector<BurnV2GroundRecord>{}, FRAME);
                warm[tinted] += stage.warm(STRIP_LEFT);
            }
        }
        require(warm[0] > 0, "fire-color: the default trail shows no warm light");
        require(warm[1] * 50 < warm[0],
            "fire-color: warm pixels default=" + std::to_string(warm[0]) +
                " tinted=" + std::to_string(warm[1]));
        evidence("(11) fire-color",
            "warm pixels default=" + std::to_string(warm[0]) +
                " tinted=" + std::to_string(warm[1]));
    }

    // (12) A window that grows, springs 8 px past its goal and settles leaves no line around it.
    {
        Stage stage(program, fbo, texture, wallpaper, 12);
        const auto grown = [](double g) { return Box{300 - g, 200 - g, 600 + 2 * g, 300 + 2 * g}; };
        const std::array<double, 9> path{-150, -90, -40, -10, 5, 8, 6, 2, 0};
        for (std::size_t i = 1; i < path.size(); ++i)
            stage.step(
                {record(HyprimateResize, grown(path[i - 1]), grown(path[i]), 1.F, 12)}, FRAME);
        std::size_t line = 0;
        std::string where;
        for (int i = 0; i < 90; ++i) {
            stage.step({}, FRAME);
            if (i < 13) continue;
            const auto painted = stage.painted(FULL);
            line = std::max(line, painted);
            if (painted && (i == 13 || i % 15 == 0))
                where += " tick " + std::to_string(i) +
                         ": above=" + std::to_string(stage.painted({0, 0, SW, 200})) +
                         " below=" + std::to_string(stage.painted({0, 500, SW, SH})) +
                         " left=" + std::to_string(stage.painted({0, 200, 300, 500})) +
                         " right=" + std::to_string(stage.painted({900, 200, SW, 500})) +
                         " inside=" + std::to_string(stage.painted({300, 200, 900, 500}));
        }
        require(line == 0,
            "spring-settle: " + std::to_string(line) + " pixels left around the window;" + where);
        evidence("(12) spring-settle", "painted around the settled window=0");
    }

    // (13) A window opening where its neighbour slides away has clear ground from its first tick.
    {
        Stage stage(program, fbo, texture, wallpaper, 13);
        const Box opening{500, 150, 600, 400};
        const Rect ground{516, 166, 1084, 534};
        std::size_t below = 0, beside = 0;
        for (int i = 0; i < 60; ++i) {
            Box a{100, 150, 1000, 400}, b = a;
            a.x -= 600.0 * std::min(i, 20) / 20;
            b.x -= 600.0 * std::min(i + 1, 20) / 20;
            std::vector<BurnV2GroundRecord> batch{
                record(HyprimateOpen, opening, opening, float(i) / 60, 1302)};
            if (i < 20) batch.insert(batch.begin(), record(HyprimateMove, a, b, 1.F, 1301));
            stage.step(batch, FRAME);
            below = std::max(below, stage.painted(ground));
            beside = std::max(beside, stage.painted({1100, 150, SW, 550}));
        }
        (void)beside;
        require(below == 0,
            "opening-ground: " + std::to_string(below) + " trail pixels below the opening window");
        evidence("(13) opening-ground", "trail below the opening window=0");
    }

    // (14) The char takes char_color, and char_opacity 0 leaves only the fire.
    {
        const std::array<std::array<float, 2>, 3> cases{{{0.F, 1.F}, {1.F, 1.F}, {1.F, 0.F}}};
        std::array<std::size_t, 3> green{}, charred{};
        for (std::size_t c = 0; c < cases.size(); ++c) {
            Stage stage(program, fbo, texture, wallpaper, 14);
            for (int i = 0; i < 120; ++i) {
                Box a = window, b = window;
                a.x += 500.0 * std::min(i, SAMPLES) / SAMPLES;
                b.x += 500.0 * std::min(i + 1, SAMPLES) / SAMPLES;
                auto r = record(HyprimateMove, a, b, 1.F, 14);
                r.char_color = {0.F, 1.F, 0.F, cases[c][0]};
                r.char_opacity = cases[c][1];
                r.fragment_density = 0;  // Flying pieces keep their char; a few ash flakes remain.
                stage.step(i < SAMPLES ? std::vector{r} : std::vector<BurnV2GroundRecord>{}, FRAME);
                green[c] += stage.green(STRIP_LEFT);
                charred[c] += stage.charred(STRIP_LEFT);
            }
        }
        const std::string counts = "green pixels default=" + std::to_string(green[0]) +
                                   " tinted=" + std::to_string(green[1]) +
                                   " tinted at opacity 0=" + std::to_string(green[2]) +
                                   "; charred default=" + std::to_string(charred[0]) +
                                   " at opacity 0=" + std::to_string(charred[2]);
        require(green[0] == 0 && green[1] > 10000 && green[2] == 0 && charred[0] > 10000 &&
                    charred[2] * 100 < charred[0],
            "char: " + counts);
        evidence("(14) char", counts);
    }

    // (15) fire_distance ends the fire, char and embers behind the window, or keeps them longer.
    {
        // At the end of the drag the window's left edge is at x=800.
        const Rect beyond{300, 0, 560, SH}, first{300, 200, 400, 500};
        const std::array<float, 3> distances{0.F, 150.F, 1500.F};
        std::array<std::size_t, 3> far{}, late{}, near{};
        for (std::size_t c = 0; c < distances.size(); ++c) {
            Stage stage(program, fbo, texture, wallpaper, 15);
            stage.fire_distance = distances[c];
            stage.sweep(15, window, 500);
            far[c] = stage.painted(beyond);
            near[c] = stage.painted({700, 200, 800, 500});
            for (int i = 0; i < 42; ++i) stage.step({}, FRAME);
            late[c] = stage.charred(first);
            double idle = 0;
            while (stage.step({}, FRAME).status != HyprimateContinuationComplete) {
                idle += FRAME;
                require(idle < 8, "fire-distance: the trail never ends");
            }
            require(stage.painted(FULL) == 0, "fire-distance: paint left at Complete");
        }
        std::string counts;
        for (std::size_t c = 0; c < distances.size(); ++c)
            counts += " [" + std::to_string(int(distances[c])) +
                      " px: near=" + std::to_string(near[c]) + " far=" + std::to_string(far[c]) +
                      " late char=" + std::to_string(late[c]) + "]";
        require(far[0] > 10000 && far[1] == 0 && near[1] > 10000 && late[2] > 10 * late[0] + 1000,
            "fire-distance:" + counts);
        evidence("(15) fire-distance", counts);
    }

    // (16) fire_size sets how much rises above the trail, inside the declared footprint.
    {
        const std::array<float, 4> sizes{0.F, .5F, 1.F, 2.5F};
        std::array<std::size_t, 4> flames{};
        std::string counts;
        bool contained = true;
        for (std::size_t c = 0; c < sizes.size(); ++c) {
            Stage stage(program, fbo, texture, wallpaper, 16);
            stage.fire_size = sizes[c];
            const Box low{300, 400, 400, 300};
            int over = 0;  // px of paint above the declared footprint
            const auto peak = [&] {
                std::size_t most = 0;
                for (int i = 0; i < SAMPLES + 40; ++i) {
                    Box a = low, b = low;
                    a.x += 500.0 * i / SAMPLES;
                    b.x += 500.0 * (i + 1) / SAMPLES;
                    auto r = record(HyprimateMove, a, b, 1.F, 16);
                    r.fire_size = sizes[c];
                    r.fragment_density = 0;
                    r.ember_density = 0;
                    const auto result = stage.step(
                        i < SAMPLES ? std::vector{r} : std::vector<BurnV2GroundRecord>{}, FRAME);
                    most = std::max(most, stage.flames({0, 0, SW, 380}));
                    const int top = int(result.footprint[1]);
                    while (over < top && stage.painted({0, 0, SW, top - over}) > 0) over += 5;
                }
                return most;
            }();
            flames[c] = peak;
            counts += " [" + std::to_string(sizes[c]) + ": " + std::to_string(peak) +
                      (over ? ", " + std::to_string(over) + " px above the footprint" : "") + "]";
            contained &= over == 0;
        }
        require(contained && flames[0] * 100 < flames[2] && flames[1] < flames[2] &&
                    flames[2] * 3 < flames[3] * 2,
            "fire-size: flame pixels above the trail" + counts);
        evidence("(16) fire-size", "flame pixels above the trail" + counts);
    }

    // (17) Isolate the glowing sheet from airborne flames and debris.
    {
        std::array<std::size_t, 3> hot{}, residue{};
        for (int c = 0; c < 3; ++c) {
            Stage stage(program, fbo, texture, wallpaper, 17);
            Box end = window;
            end.x += 500;
            auto r = record(HyprimateMove, window, end, 1.F, 17);
            r.fire_size = r.fragment_density = r.ember_density = 0;
            r.fire_lifetime = c == 1 ? 3.F : .2F;
            r.char_lifetime = c == 2 ? 4.F : .2F;
            stage.step({r}, FRAME);
            for (int i = 1; i <= 45; ++i) {
                const auto result = stage.step({}, .1);
                if (i == 6) hot[c] = stage.warm(STRIP_LEFT);
                if (i == 33) residue[c] = stage.charred(STRIP_LEFT);
                if (result.status == HyprimateContinuationComplete) break;
            }
            require(stage.painted(FULL) == 0, "trail remained after both lifetimes");
        }
        require(hot[1] > 100 && hot[0] == 0 && hot[2] == 0,
            "fire lifetime must control the hot edge alone");
        require(residue[2] > 1000 && residue[0] == 0 && residue[1] == 0,
            "char lifetime must retain cooled residue past automatic expiry");
        evidence("(17) lifetimes",
            "hot=" + std::to_string(hot[1]) + " residue=" + std::to_string(residue[2]));
    }

    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &texture);
    glDeleteTextures(1, &wallpaper);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Burn ground replay: %s\n", e.what());
    return 1;
}

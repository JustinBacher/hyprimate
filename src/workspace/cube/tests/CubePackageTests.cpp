#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "workspace/WorkspaceTransition.hpp"

namespace {
    using namespace hyprimate;
    using workspace::Direction;
    using workspace::Transition;
    using workspace::WorkspaceMotion;

    using Pixel = std::array<std::uint8_t, 4>;
    using Image = std::vector<Pixel>;
    static_assert(sizeof(Pixel) == 4);

    enum class Variant : int { Solid = 0, InsideOut = 1 };

    struct Settings {
        Variant variant = Variant::Solid;
        float tilt = 0.F;
        float zoom = 0.25F;
    };

    struct Size {
        int width;
        int height;

        std::size_t area() const {
            return static_cast<std::size_t>(width) * height;
        }
        std::size_t index(int x, int y) const {
            return static_cast<std::size_t>(y) * width + x;
        }
    };

    constexpr std::array VARIANTS{Variant::Solid, Variant::InsideOut};
    constexpr std::array DIRECTIONS{Direction::Forward, Direction::Backward};
    constexpr std::array<GLfloat, 4> CANARY{1.F, 0.F, 1.F, 1.F};
    constexpr Pixel CANARY_PIXEL{255, 0, 255, 255};
    constexpr std::array<double, 13> PHASES{
        0, .0001, .025, .1, .2, .35, .499, .5, .65, .8, .975, .9999, 1};

    bool g_update_golden = false;
    bool g_software_renderer = false;

    auto resolver(const char *name) -> shader::GlProc {
        return reinterpret_cast<shader::GlProc>(eglGetProcAddress(name));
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
        // (measured: max=1..2, mean=0.0132..0.0420, outliers(>2)=0, alpha_err=0).
        return {.max_delta = 4,
            .mean_delta = 0.10,
            .outlier_threshold = 2,
            .max_outliers = 0,
            .exact_alpha = true};
    }

    bool verify_golden(const std::string &name, Size size, const Image &pixels) {
        const auto path = std::filesystem::path(CUBE_GOLDEN_DIR) / (name + ".png");
        return golden_image::verify_or_update(path,
            static_cast<unsigned>(size.width),
            static_cast<unsigned>(size.height),
            reinterpret_cast<const std::uint8_t *>(pixels.data()),
            golden_tolerance(),
            g_update_golden,
            name.c_str());
    }

    // Synthetic desktops with distinct RGB channels plus an asymmetric green "F" witness
    // (long left stem, long upper arm, shorter middle arm) to detect any U/V flip or mirror.
    Image desktop(Size size, bool second) {
        Image pixels(size.area());
        for (int y = 0; y < size.height; ++y) {
            for (int x = 0; x < size.width; ++x) {
                const double u = (x + .5) / size.width;
                const double v = (y + .5) / size.height;
                const auto across = static_cast<std::uint8_t>(30 + 115 * u);
                const auto down = static_cast<std::uint8_t>(25 + 105 * v);
                const bool letter =
                    u >= .36 && v >= .24 && v < .75 &&
                    (u < .42 || (u < .65 && v < .31) || (u < .55 && v >= .43 && v < .50));
                pixels[size.index(x, y)] = letter   ? Pixel{24, 239, 24, 255}
                                           : second ? Pixel{down, across, 224, 255}
                                                    : Pixel{224, across, down, 255};
            }
        }
        return pixels;
    }

    class Frame {
      public:
        Frame(int width, int height) : m_width(width), m_height(height) {
            glGenTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
            glActiveTexture(GL_TEXTURE0);
            for (const auto texture : m_textures) {
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            glGenFramebuffers(1, &m_framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            // Deliberately no depth attachment, matching the workspace compositor surface.
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output(), 0);
            glDisable(GL_DITHER);
            m_valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                      glGetError() == GL_NO_ERROR;
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        ~Frame() {
            glDeleteFramebuffers(1, &m_framebuffer);
            glDeleteTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
        }
        Frame(const Frame &) = delete;
        Frame &operator=(const Frame &) = delete;

        bool valid() const {
            return m_valid;
        }
        GLuint capture(bool second) const {
            return m_textures[second ? 1 : 0];
        }
        GLuint output() const {
            return m_textures[2];
        }
        GLuint framebuffer() const {
            return m_framebuffer;
        }
        shader::Target target() const {
            return {.framebuffer = m_framebuffer,
                .texture = output(),
                .width = static_cast<unsigned>(m_width),
                .height = static_cast<unsigned>(m_height)};
        }

        void upload(bool second, std::span<const Pixel> pixels) const {
            glBindTexture(GL_TEXTURE_2D, capture(second));
            glTexSubImage2D(GL_TEXTURE_2D,
                0,
                0,
                0,
                m_width,
                m_height,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels.data());
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        void clear(const std::array<GLfloat, 4> &color) const {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
            glClearBufferfv(GL_COLOR, 0, color.data());
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        }

        void read(std::span<Pixel> pixels) const {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_framebuffer);
            glReadPixels(0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        }

      private:
        int m_width;
        int m_height;
        std::array<GLuint, 3> m_textures{};
        GLuint m_framebuffer = 0;
        bool m_valid = false;
    };

    class Runner {
      public:
        Runner(const shader::Package &package, Size size, const Settings &settings)
            : size(size),
              frame(size.width, size.height),
              captures{desktop(size, false), desktop(size, true)},
              actual(size.area()) {
            if (!frame.valid()) return;
            frame.upload(false, captures[0]);
            frame.upload(true, captures[1]);
            const auto overrides = std::string{"{\"variant\":"} +
                                   (settings.variant == Variant::Solid ? "0" : "1") +
                                   ",\"tiltDegrees\":" + std::to_string(settings.tilt) +
                                   ",\"zoom\":" + std::to_string(settings.zoom) + "}";
            const auto values = shader::parameter_values(package, overrides);
            if (!values) {
                last_error = values.error();
                return;
            }
            if (!program.initialize(package, *values, last_error, resolver)) return;
            if (!instance.initialize(program,
                    static_cast<unsigned>(size.width),
                    static_cast<unsigned>(size.height),
                    last_error))
                return;
            ready = glGetError() == GL_NO_ERROR;
        }

        bool valid() const {
            return ready;
        }

        bool render(double progress, Direction direction, bool live = true) {
            const bool reverse = direction == Direction::Backward;
            if (live) {
                instance.advance({.tick = ++tick,
                    .event = shader::Event::Workspace,
                    .progress = static_cast<float>(progress),
                    .width = static_cast<float>(size.width),
                    .height = static_cast<float>(size.height),
                    .direction = reverse ? -1.F : 1.F});
            }
            std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views{};
            views[shader::workspace_view_index(false, shader::WorkspaceView::Composite)] =
                frame.capture(reverse);
            views[shader::workspace_view_index(true, shader::WorkspaceView::Composite)] =
                frame.capture(!reverse);
            const shader::Source source{.width = static_cast<unsigned>(size.width),
                .height = static_cast<unsigned>(size.height),
                .workspace_views = views};
            frame.clear(CANARY);
            if (!instance.render(source, frame.target(), live, last_error)) return false;
            frame.read(actual);
            if (glGetError() != GL_NO_ERROR) {
                last_error = "GL error after Cube package render";
                return false;
            }
            return true;
        }

        bool render_raw_views(GLuint source_tex, GLuint dest_tex, double progress) {
            instance.advance({.tick = ++tick,
                .event = shader::Event::Workspace,
                .progress = static_cast<float>(progress),
                .width = static_cast<float>(size.width),
                .height = static_cast<float>(size.height),
                .direction = 1.F});
            std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views{};
            views[shader::workspace_view_index(false, shader::WorkspaceView::Composite)] =
                source_tex;
            views[shader::workspace_view_index(true, shader::WorkspaceView::Composite)] = dest_tex;
            const shader::Source source{.width = static_cast<unsigned>(size.width),
                .height = static_cast<unsigned>(size.height),
                .workspace_views = views};
            frame.clear(CANARY);
            const bool ok = instance.render(source, frame.target(), true, last_error);
            frame.read(actual);
            return ok;
        }

        Pixel pixel(double x, double y) const {
            return actual[size.index(
                static_cast<int>(x * size.width), static_cast<int>(y * size.height))];
        }

        bool no_canary_and_opaque() const {
            for (const auto &p : actual) {
                if (p == CANARY_PIXEL || p[3] != 255) return false;
            }
            return true;
        }

        Size size;
        Frame frame;
        shader::Program program;
        shader::Instance instance;
        std::array<Image, 2> captures;
        Image actual;
        std::uint64_t tick = 0;
        std::string last_error;
        bool ready = false;
    };

    bool check_exact_endpoint(const Image &actual, const Image &expected, const char *label) {
        const auto first = std::mismatch(actual.begin(), actual.end(), expected.begin());
        if (first.first != actual.end()) {
            std::fprintf(stderr,
                "%s endpoint mismatch at pixel %td: %u/%u/%u/%u vs %u/%u/%u/%u\n",
                label,
                first.first - actual.begin(),
                unsigned((*first.first)[0]),
                unsigned((*first.first)[1]),
                unsigned((*first.first)[2]),
                unsigned((*first.first)[3]),
                unsigned((*first.second)[0]),
                unsigned((*first.second)[1]),
                unsigned((*first.second)[2]),
                unsigned((*first.second)[3]));
            return false;
        }
        return true;
    }

    bool check_near_endpoint(const Image &actual, const Image &expected, const char *label) {
        std::uint64_t total_error = 0;
        std::size_t outliers = 0;
        for (std::size_t i = 0; i < actual.size(); ++i) {
            int worst = 0;
            for (int c = 0; c < 3; ++c) {
                const int delta = std::abs(actual[i][c] - expected[i][c]);
                total_error += delta;
                worst = std::max(worst, delta);
            }
            if (worst > 24 || actual[i][3] != 255) ++outliers;
        }
        const auto mean = static_cast<double>(total_error) / (3 * actual.size());
        if (mean > 1.25 || outliers * 100 > actual.size()) {
            std::fprintf(stderr,
                "%s near-endpoint discontinuity: mean=%.3f outliers=%zu/%zu\n",
                label,
                mean,
                outliers,
                actual.size());
            return false;
        }
        return true;
    }

    bool belongs_to(Pixel pixel, bool second) {
        const auto owner = pixel[second ? 2 : 0];
        return owner > std::max(pixel[1], pixel[second ? 0 : 2]) + 50;
    }

    struct Coverage {
        std::size_t count = 0;
        double x = 0, y = 0;
    };

    Coverage measure_coverage(const Runner &runner, bool second) {
        Coverage result;
        for (int y = 0; y < runner.size.height; ++y) {
            for (int x = 0; x < runner.size.width; ++x) {
                if (!belongs_to(runner.actual[runner.size.index(x, y)], second)) continue;
                ++result.count;
                result.x += x;
                result.y += y;
            }
        }
        return result;
    }

    bool check_owner_order(const Runner &runner) {
        const auto left = measure_coverage(runner, false);
        const auto right = measure_coverage(runner, true);
        if (left.count <= runner.size.area() / 20 || right.count <= runner.size.area() / 20) {
            std::fprintf(stderr, "Cube owner coverage too small\n");
            return false;
        }
        if (!(left.x / left.count + runner.size.width / 10. < right.x / right.count)) {
            std::fprintf(stderr, "Cube left/right desktop owners inverted\n");
            return false;
        }
        return true;
    }

    bool is_letter(Pixel pixel) {
        return pixel[1] > std::max(pixel[0], pixel[2]) + 65;
    }

    bool check_upright_letter(const Runner &runner, bool right_half) {
        const int begin = right_half ? runner.size.width / 2 : 0;
        const int end = begin + runner.size.width / 2;
        int left = end, right = begin;
        for (int y = 0; y < runner.size.height; ++y) {
            for (int x = begin; x < end; ++x) {
                if (!is_letter(runner.actual[runner.size.index(x, y)])) continue;
                left = std::min(left, x);
                right = std::max(right, x);
            }
        }
        if (right - left < 12) {
            std::fprintf(stderr, "Cube F-witness missing or too narrow\n");
            return false;
        }
        struct Slice {
            int top;
            int bottom = 0;
            int count = 0;
            int sum_y = 0;
        } stem{runner.size.height}, arm{runner.size.height};
        const int edge = (right - left) / 6;
        for (int y = 0; y < runner.size.height; ++y) {
            for (int x = left; x <= right; ++x) {
                if (x > left + edge && x < right - edge) continue;
                if (!is_letter(runner.actual[runner.size.index(x, y)])) continue;
                auto &slice = x <= left + edge ? stem : arm;
                slice.top = std::min(slice.top, y);
                slice.bottom = std::max(slice.bottom, y);
                ++slice.count;
                slice.sum_y += y;
            }
        }
        if (stem.count == 0 || arm.count == 0 ||
            !(stem.bottom - stem.top > 1.4 * (arm.bottom - arm.top)) ||
            !(static_cast<double>(arm.sum_y) / arm.count + 3 <
                static_cast<double>(stem.sum_y) / stem.count)) {
            std::fprintf(stderr, "Cube F-witness flipped or mirrored (right=%d)\n", right_half);
            return false;
        }
        return true;
    }

    bool check_endpoints_and_phases(const shader::Package &package, bool quick) {
        const std::vector<Size> sizes = quick
                                            ? std::vector<Size>{{131, 209}}
                                            : std::vector<Size>{{320, 180}, {297, 127}, {131, 209}};
        const std::vector<float> zooms =
            quick ? std::vector<float>{0.F} : std::vector<float>{0.F, 1.F};
        const std::vector<float> tilts =
            quick ? std::vector<float>{0.F} : std::vector<float>{-20.F, 20.F};
        for (const auto size : sizes) {
            for (const auto variant : VARIANTS) {
                for (const auto zoom : zooms) {
                    for (const auto tilt : tilts) {
                        Runner runner(package, size, {variant, tilt, zoom});
                        if (!runner.valid()) {
                            std::fprintf(
                                stderr, "Cube runner init failed: %s\n", runner.last_error.c_str());
                            return false;
                        }
                        for (const auto direction : DIRECTIONS) {
                            const bool backward = direction == Direction::Backward;
                            for (const auto phase : PHASES) {
                                if (quick && phase != 0 && phase != .2 && phase != .5 &&
                                    phase != .8 && phase != 1)
                                    continue;
                                if (!runner.render(phase, direction, true) ||
                                    !runner.no_canary_and_opaque()) {
                                    std::fprintf(stderr,
                                        "Cube render incomplete %dx%d variant=%d phase=%g: %s\n",
                                        size.width,
                                        size.height,
                                        int(variant),
                                        phase,
                                        runner.last_error.c_str());
                                    return false;
                                }
                                if (phase == 0. || phase == 1.) {
                                    const auto &expected =
                                        runner.captures[(phase == 1.) ^ backward];
                                    if (!check_exact_endpoint(runner.actual, expected, "Cube"))
                                        return false;
                                } else if (phase == .0001 || phase == .9999) {
                                    const auto &expected = runner.captures[(phase > .5) ^ backward];
                                    if (!check_near_endpoint(runner.actual, expected, "Cube"))
                                        return false;
                                }
                                if (phase == .5) {
                                    const auto committed = runner.actual;
                                    runner.instance.advance({.tick = ++runner.tick,
                                        .event = shader::Event::Workspace,
                                        .progress = .85F,
                                        .width = static_cast<float>(size.width),
                                        .height = static_cast<float>(size.height),
                                        .direction = backward ? -1.F : 1.F});
                                    if (!runner.render(phase, direction, false) ||
                                        runner.actual != committed) {
                                        std::fprintf(stderr,
                                            "Cube replay did not preserve committed frame\n");
                                        return false;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        return true;
    }

    bool check_geometry_goldens_and_behavior(const shader::Package &package) {
        constexpr Size SIZE{320, 180};

        // 1. Midpoint corner vs room geometry, upright F witnesses, and goldens.
        {
            Runner solid(package, SIZE, {Variant::Solid, 0.F, .25F});
            Runner room(package, SIZE, {Variant::InsideOut, 0.F, .45F});
            if (!solid.valid() || !room.valid()) return false;

            for (const auto direction : DIRECTIONS) {
                const bool backward = direction == Direction::Backward;
                if (!solid.render(.5, direction) || !solid.no_canary_and_opaque()) return false;
                if (!check_owner_order(solid) || !check_upright_letter(solid, false) ||
                    !check_upright_letter(solid, true))
                    return false;
                const auto solidAbove = solid.pixel(.5, .08);
                const auto solidBelow = solid.pixel(.5, .92);
                const auto bevel = solid.pixel(.5, .5);
                if (!(solidAbove[0] < 36 && solidBelow[0] < 36 && !belongs_to(bevel, false) &&
                        !belongs_to(bevel, true) && bevel[0] > solidBelow[0] + 10)) {
                    std::fprintf(stderr, "Cube solid corner sky/bevel check failed\n");
                    return false;
                }
                if (!verify_golden(
                        backward ? "solid-rev-p050" : "solid-fwd-p050", SIZE, solid.actual))
                    return false;

                if (!room.render(.5, direction) || !room.no_canary_and_opaque()) return false;
                if (!check_owner_order(room) || !check_upright_letter(room, false) ||
                    !check_upright_letter(room, true))
                    return false;
                const auto ceiling = room.pixel(.5, .08);
                const auto floor = room.pixel(.5, .92);
                if (!(belongs_to(room.pixel(.5 - 1. / SIZE.width, .5), false) &&
                        belongs_to(room.pixel(.5, .5), true) && !belongs_to(ceiling, false) &&
                        !belongs_to(ceiling, true) && !belongs_to(floor, false) &&
                        !belongs_to(floor, true) && floor[0] > solidBelow[0] + 20 &&
                        floor[0] > ceiling[0] + 15)) {
                    std::fprintf(stderr, "Cube inside-out room seam/floor/ceiling check failed\n");
                    return false;
                }
                if (!verify_golden(backward ? "room-rev-p050" : "room-fwd-p050", SIZE, room.actual))
                    return false;
            }
        }

        // 2. Direction controls which workspace crosses center at 0.35 vs 0.65.
        for (const auto variant : VARIANTS) {
            Runner runner(package, SIZE, {variant, 0.F, variant == Variant::Solid ? .25F : .45F});
            if (!runner.valid()) return false;
            for (const auto direction : DIRECTIONS) {
                const bool sourceIsBlue = direction == Direction::Backward;
                if (!runner.render(.35, direction) ||
                    !belongs_to(runner.pixel(.5, .5), sourceIsBlue)) {
                    std::fprintf(stderr, "Cube p=0.35 center owner wrong\n");
                    return false;
                }
                if (!runner.render(.65, direction) ||
                    !belongs_to(runner.pixel(.5, .5), !sourceIsBlue)) {
                    std::fprintf(stderr, "Cube p=0.65 center owner wrong\n");
                    return false;
                }
            }
        }

        // 3. Zoom retreats and tilt is signed (with golden captures for tilt/zoom variants).
        for (const auto variant : VARIANTS) {
            Runner close_runner(package, SIZE, {variant, 0.F, 0.F});
            Runner far_runner(package, SIZE, {variant, 0.F, 1.F});
            if (!close_runner.valid() || !far_runner.valid()) return false;
            if (!close_runner.render(.5, Direction::Forward) ||
                !far_runner.render(.5, Direction::Forward))
                return false;
            const auto large = measure_coverage(close_runner, false).count +
                               measure_coverage(close_runner, true).count;
            const auto small = measure_coverage(far_runner, false).count +
                               measure_coverage(far_runner, true).count;
            if (!(small > SIZE.area() / 8 && large > small + SIZE.area() / 30)) {
                std::fprintf(stderr, "Cube zoom retreat check failed\n");
                return false;
            }
            if (variant == Variant::Solid) {
                if (!far_runner.render(.35, Direction::Forward) ||
                    !verify_golden("solid-zoom1-p035", SIZE, far_runner.actual))
                    return false;
            }

            std::array<double, 3> center_y{};
            const float zoom = variant == Variant::Solid ? .25F : .45F;
            for (std::size_t i = 0; i < center_y.size(); ++i) {
                const float tilt = (static_cast<float>(i) - 1.F) * 20.F;
                Runner tilted(package, SIZE, {variant, tilt, zoom});
                if (!tilted.valid() || !tilted.render(.5, Direction::Forward)) return false;
                const auto left = measure_coverage(tilted, false);
                const auto right = measure_coverage(tilted, true);
                if (left.count + right.count == 0) return false;
                center_y[i] = (left.y + right.y) / (left.count + right.count);
                if (variant == Variant::Solid && i == 0 &&
                    !verify_golden("solid-tilt-neg20-p050", SIZE, tilted.actual))
                    return false;
                if (variant == Variant::Solid && i == 2 &&
                    !verify_golden("solid-tilt-pos20-p050", SIZE, tilted.actual))
                    return false;
                if (variant == Variant::InsideOut && i == 2 &&
                    !verify_golden("room-tilt-pos20-p050", SIZE, tilted.actual))
                    return false;
            }
            const double step = SIZE.height * .02 * (variant == Variant::Solid ? -1. : 1.);
            if (!((center_y[1] - center_y[0]) / step > 1. &&
                    (center_y[2] - center_y[1]) / step > 1.)) {
                std::fprintf(stderr, "Cube signed tilt progression failed\n");
                return false;
            }
        }

        // 4. Transition reversal preserves pose continuity and lands on exact source.
        for (const auto variant : VARIANTS) {
            Runner runner(package, SIZE, {variant, 0.F, variant == Variant::Solid ? .25F : .45F});
            if (!runner.valid()) return false;
            for (const auto direction : DIRECTIONS) {
                constexpr double duration = .6;
                Transition path;
                if (!path.begin(direction, duration)) return false;
                path.advance(duration / 2);
                const WorkspaceMotion presented = path.motion();
                if (!runner.render(presented.position, path.direction())) return false;
                const Image before_return = runner.actual;
                path.retarget(false, duration, presented);
                if (path.direction() != direction || path.progress() != presented.position)
                    return false;
                if (!runner.render(path.progress(), path.direction()) ||
                    runner.actual != before_return) {
                    std::fprintf(stderr, "Cube reversal jumped at retarget\n");
                    return false;
                }
                bool checked_returning = false;
                for (int i = 0; i < 120 && path.active(); ++i) {
                    path.advance(1. / 120.);
                    if (!checked_returning && path.progress() < .45 && path.progress() > .35 &&
                        path.velocity() < 0.) {
                        if (!runner.render(path.progress(), path.direction()) ||
                            !check_owner_order(runner) ||
                            !belongs_to(runner.pixel(.5, .5), direction == Direction::Backward)) {
                            std::fprintf(stderr, "Cube returning owners invalid\n");
                            return false;
                        }
                        checked_returning = true;
                    }
                }
                if (!checked_returning || path.active() || path.progress() != 0.) return false;
                if (!runner.render(path.progress(), path.direction()) ||
                    !check_exact_endpoint(runner.actual,
                        runner.captures[direction == Direction::Backward],
                        "reversal"))
                    return false;
            }
        }

        // 5. Aliased output texture is rejected without touching the framebuffer canary.
        {
            Runner runner(package, SIZE, {Variant::Solid, 0.F, .25F});
            if (!runner.valid()) return false;
            const auto a = runner.frame.capture(false);
            const auto b = runner.frame.capture(true);
            const auto out = runner.frame.output();
            for (const auto &[src, dst, p] : {std::tuple{out, b, .5},
                     std::tuple{a, out, .5},
                     std::tuple{out, b, 0.},
                     std::tuple{a, out, 1.}}) {
                if (runner.render_raw_views(src, dst, p)) {
                    std::fprintf(stderr, "Cube accepted aliased output view\n");
                    return false;
                }
                if (!std::ranges::all_of(
                        runner.actual, [](Pixel px) { return px == CANARY_PIXEL; })) {
                    std::fprintf(stderr, "Cube rejected draw modified framebuffer\n");
                    return false;
                }
            }
        }

        return glGetError() == GL_NO_ERROR;
    }

    auto half_bits(float value) -> std::uint16_t {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        const auto sign = static_cast<std::uint16_t>((bits >> 16) & 0x8000U);
        const int exponent = static_cast<int>((bits >> 23) & 0xFFU) - 127;
        std::uint32_t fraction = bits & 0x7FFFFFU;
        if (exponent >= 16) return static_cast<std::uint16_t>(sign | 0x7C00U);
        if (exponent < -24) return sign;
        if (exponent < -14) {
            fraction |= 0x800000U;
            const int shift = -14 - exponent;
            fraction = shift >= 25 ? 0U : fraction >> shift;
            return static_cast<std::uint16_t>(sign | static_cast<std::uint16_t>(fraction));
        }
        return static_cast<std::uint16_t>(sign | static_cast<std::uint16_t>((exponent + 15) << 10) |
                                          static_cast<std::uint16_t>(fraction >> 13));
    }

    // Simulated HDR: feed RGBA16F workspace views whose destination exceeds 1.0 and verify
    // unclamped extended-range values survive both endpoint and mid-transition rendering.
    bool extended_range(const shader::Package &package, bool &executed) {
        constexpr Size size{96, 64};
        constexpr std::array<float, 4> source{0.20F, 0.35F, 0.50F, 1.0F};
        constexpr std::array<float, 4> dest{2.50F, 1.50F, 0.75F, 1.0F};
        std::array<GLuint, 3> textures{};
        glGenTextures(3, textures.data());
        const auto make = [&](GLuint texture, const std::array<float, 4> &color) {
            std::vector<std::uint16_t> pixels(size.area() * 4);
            for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
                for (int c = 0; c < 4; ++c) pixels[i + c] = half_bits(color[c]);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA16F,
                size.width,
                size.height,
                0,
                GL_RGBA,
                GL_HALF_FLOAT,
                pixels.data());
            glBindTexture(GL_TEXTURE_2D, 0);
        };
        make(textures[0], source);
        make(textures[1], dest);
        glBindTexture(GL_TEXTURE_2D, textures[2]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA16F,
            size.width,
            size.height,
            0,
            GL_RGBA,
            GL_HALF_FLOAT,
            nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        GLuint framebuffer = 0;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[2], 0);
        glDisable(GL_DITHER);
        const bool renderable = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!renderable) {
            std::puts("extended-range RGBA16F Cube render: skipped (not color-renderable)");
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(3, textures.data());
            return true;
        }
        const auto read = [&]() {
            std::vector<float> pixels(size.area() * 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, size.width, size.height, GL_RGBA, GL_FLOAT, pixels.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            return pixels;
        };

        bool ok = glGetError() == GL_NO_ERROR;
        for (const auto variant : VARIANTS) {
            const auto overrides = std::string{"{\"variant\":"} +
                                   (variant == Variant::Solid ? "0" : "1") +
                                   ",\"tiltDegrees\":-20,\"zoom\":0.25}";
            const auto values = shader::parameter_values(package, overrides);
            std::string error;
            shader::Program program;
            shader::Instance instance;
            if (!values || !program.initialize(package, *values, error, resolver) ||
                !instance.initialize(program,
                    static_cast<unsigned>(size.width),
                    static_cast<unsigned>(size.height),
                    error)) {
                std::fprintf(stderr, "Cube extended-range setup: %s\n", error.c_str());
                ok = false;
                break;
            }
            const shader::Target target{.framebuffer = framebuffer,
                .texture = textures[2],
                .width = static_cast<unsigned>(size.width),
                .height = static_cast<unsigned>(size.height)};
            std::array<GLuint, shader::WORKSPACE_VIEW_COUNT> views{};
            views[shader::workspace_view_index(false, shader::WorkspaceView::Composite)] =
                textures[0];
            views[shader::workspace_view_index(true, shader::WorkspaceView::Composite)] =
                textures[1];
            const shader::Source view_source{.width = static_cast<unsigned>(size.width),
                .height = static_cast<unsigned>(size.height),
                .workspace_views = views};
            std::uint64_t tick = 0;
            for (const double progress : {1.0, 0.5}) {
                std::array<GLfloat, 4> clear{0, 0, 0, 0};
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
                glClearBufferfv(GL_COLOR, 0, clear.data());
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                instance.advance({.tick = ++tick,
                    .event = shader::Event::Workspace,
                    .progress = static_cast<float>(progress),
                    .width = static_cast<float>(size.width),
                    .height = static_cast<float>(size.height),
                    .direction = 1.F});
                if (!instance.render(view_source, target, true, error)) {
                    std::fprintf(stderr, "Cube extended-range render: %s\n", error.c_str());
                    ok = false;
                    break;
                }
                const auto candidate = read();
                if (progress == 1.0) {
                    for (std::size_t i = 0; i + 3 < candidate.size(); i += 4) {
                        for (int c = 0; c < 3; ++c) {
                            if (std::abs(candidate[i + c] - dest[c]) > 0.01F) {
                                std::fprintf(stderr,
                                    "Cube extended-range endpoint clamped/altered (got %.3f vs "
                                    "%.3f)\n",
                                    candidate[i + c],
                                    dest[c]);
                                ok = false;
                                break;
                            }
                        }
                        if (!ok) break;
                    }
                } else {
                    std::size_t bright = 0;
                    float max_val = 0.F;
                    for (std::size_t i = 0; i + 3 < candidate.size(); i += 4) {
                        max_val = std::max(max_val, candidate[i]);
                        if (candidate[i] >= 2.0F) ++bright;
                    }
                    if (bright < size.area() / 10 || max_val < 2.2F) {
                        std::fprintf(stderr,
                            "Cube extended-range mid-phase clamped (variant=%d bright=%zu "
                            "max=%.3f)\n",
                            int(variant),
                            bright,
                            max_val);
                        ok = false;
                    }
                }
            }
        }
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(3, textures.data());
        ok = glGetError() == GL_NO_ERROR && ok;
        executed = ok;
        if (executed) std::puts("extended-range RGBA16F Cube render: values >2.0 preserved");
        return ok;
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc < 2) {
        std::fprintf(stderr,
            "usage: cube-package-tests EFFECT.json [--require-es30] [--require-fp16] [--quick] "
            "[--update-golden]\n");
        return 2;
    }
    try {
        bool require_es30 = false, require_fp16 = false, quick = false;
        for (int i = 2; i < argc; ++i) {
            const std::string_view arg{argv[i]};
            if (arg == "--require-es30")
                require_es30 = true;
            else if (arg == "--require-fp16")
                require_fp16 = true;
            else if (arg == "--quick")
                quick = true;
            else if (arg == "--update-golden")
                g_update_golden = true;
            else
                return 2;
        }
        const gl_harness::CContext context(1, 1);
        if (!context.valid()) return 77;
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        std::printf("%s | %s\n", version ? version : "unknown", renderer ? renderer : "unknown");
        if (renderer != nullptr) {
            const std::string_view r(renderer);
            g_software_renderer = r.find("llvmpipe") != std::string_view::npos ||
                                  r.find("softpipe") != std::string_view::npos;
        }
        if (require_es30 && (!version || !std::string_view(version).starts_with("OpenGL ES 3.0 ")))
            return 1;
        const auto package = shader::load_package(argv[1]);
        if (!package) {
            std::fprintf(stderr, "%s\n", package.error().c_str());
            return 1;
        }
        bool ok = check_endpoints_and_phases(*package, quick);
        if (ok) ok = check_geometry_goldens_and_behavior(*package);
        bool fp16_executed = false;
        if (ok) ok = extended_range(*package, fp16_executed);
        if (ok)
            std::printf(
                "Cube package passed golden, endpoint, geometry, reversal, and replay checks "
                "(%s); RGBA16F %s\n",
                quick ? "quick" : "full",
                fp16_executed ? "executed" : "skipped");
        if (ok && require_fp16 && !fp16_executed) return 77;
        return ok ? 0 : 1;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "non-std exception escaped main\n");
        return 1;
    }
}

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <png.h>
#include <wasmtime.h>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperMaterial.hpp"
#include "window/paper/PaperShaders.hpp"

namespace {
    using namespace hyprimate;
    using namespace hyprimate::shader;
    using Pixel = std::array<unsigned char, 4>;
    constexpr int W = 540, H = 380, PAD = 32, CW = W + 2 * PAD, CH = H + 2 * PAD;
    constexpr Box CAPTURE{0, 0, W, H};
    constexpr double STEP = 1.0 / 60.0;

    void require(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    struct Image {
        GLuint texture = 0, fbo = 0;
        int width, height;
        Image(int w, int h, std::span<const Pixel> data = {}) : width(w), height(h) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (!data.empty())
                glTexSubImage2D(
                    GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "incomplete fixture FBO");
        }
        ~Image() {
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &texture);
        }
        Image(const Image &) = delete;
        std::vector<Pixel> pixels() const {
            std::vector<Pixel> pixels(static_cast<std::size_t>(width) * height);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            require(glGetError() == GL_NO_ERROR, "fixture readback failed");
            return pixels;
        }
    };

    struct Native {
        GLuint program;
        CPaperMaterial material;
        explicit Native(std::string_view fragment = paper_shader::FRAGMENT)
            : program(gl_harness::build_program(paper_shader::VERTEX, fragment)) {
            require(material.initialize(program), "native Paper program initialization failed");
        }
        ~Native() {
            material.release();
            glDeleteProgram(program);
        }
        void render(const PaperSurface &surface, GLuint source, const Image &target) {
            const SPaperTarget description{.canvas = {CW, CH},
                .origin = {-PAD, -PAD},
                .source = CAPTURE,
                .texture_size = {W, H},
                .output_top_first = true};
            require(material.draw(surface, description, source, target.fbo),
                "native Paper material draw failed");
        }
    };
    // Use the same native mesh/depth path, but omit lighting and projected desktop shadows.
    constexpr std::string_view FLAT_COVERAGE_FRAGMENT = R"GLSL(#version 300 es
precision highp float;
precision highp int;
in vec2 materialUV;
uniform sampler2D image;
uniform vec4 uvTransform, uvBounds;
uniform float opacity;
uniform int depthPass;
out vec4 color;
void main() {
    if (depthPass == 2) discard;
    if (depthPass != 0) { color = vec4(0.0); return; }
    vec2 uv = clamp(uvTransform.xy + materialUV * uvTransform.zw, uvBounds.xy, uvBounds.zw);
    float alpha = texture(image, uv).a;
    if (alpha <= 0.001) discard;
    color = vec4(alpha * opacity);
}
)GLSL";

    void save(
        const std::filesystem::path &path, unsigned w, unsigned h, std::span<const Pixel> frame) {
        png_image description{};
        description.version = PNG_IMAGE_VERSION;
        description.width = w;
        description.height = h;
        description.format = PNG_FORMAT_RGBA;
        require(png_image_write_to_file(&description, path.c_str(), 0, frame.data(), 0, nullptr),
            "writing " + path.string() + ": " + description.message);
    }

    std::vector<Pixel> specimen() {
        std::vector<Pixel> pixels(W * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const bool notch = x >= 168 && x <= 270 && y >= 120 && y <= 235;
                const auto alpha = notch ? 0 : x < 86 && y > 218 ? 135 : 255;
                const bool stripe = x > 310 && x < 335 && y < 271;
                pixels[y * W + x] = {
                    static_cast<unsigned char>((stripe ? 245 : 48 + x * 155 / W) * alpha / 255),
                    static_cast<unsigned char>((35 + y * 163 / H) * alpha / 255),
                    static_cast<unsigned char>((stripe ? 40 : 210 - y * 123 / H) * alpha / 255),
                    static_cast<unsigned char>(alpha)};
            }
        return pixels;
    }

    std::vector<Pixel> rounded_shape() {
        constexpr int radius = 48;
        std::vector<Pixel> pixels(W * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const int cx = std::clamp(x, radius, W - radius - 1);
                const int cy = std::clamp(y, radius, H - radius - 1);
                const bool inside = (x - cx) * (x - cx) + (y - cy) * (y - cy) <= radius * radius;
                const auto red = static_cast<unsigned char>(inside ? 64 + x * 160 / W : 0);
                pixels[y * W + x] = {red, 17, 239, 255};
            }
        return pixels;
    }

    std::vector<Pixel> shape_color(const std::vector<Pixel> &shape) {
        std::vector<Pixel> pixels(W * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const auto alpha = shape[y * W + x][0];
                pixels[y * W + x] = {static_cast<unsigned char>(alpha * (24 + x * 170 / W) / 255),
                    static_cast<unsigned char>(alpha * (205 - y * 150 / H) / 255),
                    static_cast<unsigned char>(alpha * (35 + (x + y) * 150 / (W + H)) / 255),
                    alpha};
            }
        return pixels;
    }

    std::vector<Pixel> transparent_glass() {
        std::vector<Pixel> pixels(W * H);
        for (auto &pixel : pixels) pixel = {231, 13, 197, 0};
        return pixels;
    }

    void box(double (&to)[4], Box value) {
        to[0] = value.x;
        to[1] = value.y;
        to[2] = value.w;
        to[3] = value.h;
    }

    void verify_desktop_shadow_matte(Instance &instance,
        const Source &window_source,
        const Target &target,
        std::uint64_t request_tick,
        std::uint64_t source_tick,
        const PaperSurface &surface,
        const Image &package_image,
        const Image &control,
        Native &coverage_renderer) {
        const auto shapePixels = rounded_shape();
        const auto colorPixels = shape_color(shapePixels);
        const Image shapeImage(W, H, shapePixels);
        const Image colorImage(W, H, colorPixels), matte(CW, CH);
        const Source shapeSource{.texture = shapeImage.texture, .width = W, .height = H};
        const WindowMatteTarget matteTarget{
            .framebuffer = matte.fbo, .texture = matte.texture, .shape = &shapeSource};

        coverage_renderer.render(surface, colorImage.texture, control);
        const auto expectedMatte = control.pixels();
        coverage_renderer.render(surface, window_source.texture, control);
        const auto expectedWindow = control.pixels();
        std::string error;
        const bool rendered = instance.render_window_pair(
            window_source, target, WindowDrawMode::Replay, request_tick, &matteTarget, error);
        const std::string detail = error.empty() ? "no renderer diagnostic" : error;
        require(rendered, "Paper desktop-shadow shape matte replay: " + detail);

        const auto color = package_image.pixels();
        const auto coverage = matte.pixels();
        unsigned desktop_only = 0;
        for (std::size_t pixel = 0; pixel < coverage.size(); ++pixel) {
            const auto expected = expectedMatte[pixel][3];
            for (unsigned channel = 0; channel < 4; ++channel)
                require(std::abs(int(coverage[pixel][channel]) - int(expected)) <= 4,
                    "Paper desktop shadow leaked into shape matte");
            if (color[pixel][3] > expectedWindow[pixel][3] + 3) {
                ++desktop_only;
                require(std::abs(int(coverage[pixel][3]) - int(expected)) <= 4,
                    "Paper desktop shadow leaked into shape matte");
            }
        }
        require(desktop_only > 0, "Paper desktop-shadow exclusion fixture had no shadow coverage");
        const auto *committed = instance.window_pose(WindowPoseSelection::Committed);
        require(
            committed && committed->tick == request_tick && committed->frame.tick == source_tick,
            "Paper desktop-shadow matte changed the selected worker pose");
    }

    // Separately exercise self-occlusion, which the fixed Flutter trace does
    // not produce measurably. Give both renderers the same two parallel panels
    // and the same material. Only the fixture topology and WASM data change.
    void folded_witness(Package package,
        const Values &values,
        wasm::WindowWorkerPool &pool,
        const Source &source,
        const Target &target,
        const Image &native_image,
        const Image &package_image,
        const Image &control,
        Native &native,
        Native &without_self,
        Native &coverage_renderer,
        const std::filesystem::path &directory) {
        PaperInteraction generator;
        PaperSurface fold;
        animation::Step step{};
        step.body = step.capture = CAPTURE;
        (void)generator.advance(fold, PaperInteractionParams{}, step);
        constexpr std::array<unsigned, 4> receiver{0, 24, 624, 600};
        constexpr std::array<unsigned, 4> caster{26, 30, 130, 126};
        constexpr std::array corners{
            Vec2{-.33, -.18}, Vec2{-.03, -.18}, Vec2{-.03, .18}, Vec2{-.33, .18}};
        for (std::size_t i = 0; i < caster.size(); ++i)
            fold.points[caster[i]].position = {corners[i].x, corners[i].y, .22};
        fold.faces.clear();
        auto &indices = package.meshes.front().indices;
        indices.clear();
        for (const auto &panel : {receiver, caster}) {
            fold.faces.push_back({{panel[0], panel[1], panel[2]}, {}});
            fold.faces.push_back({{panel[0], panel[2], panel[3]}, {}});
            indices.insert(
                indices.end(), {panel[0], panel[1], panel[2], panel[0], panel[2], panel[3]});
        }
        fold.opacity = .75F;
        fold.shadow_strength = .65;
        native.render(fold, source.texture, native_image);
        const auto reference = native_image.pixels();
        std::array<std::array<float, 6>, 625> geometry{};
        require(native.material.vertices().size() == fold.faces.size() * 3,
            "fold reference mesh layout");
        for (std::size_t face = 0; face < fold.faces.size(); ++face)
            for (unsigned corner = 0; corner < 3; ++corner) {
                const auto &v = native.material.vertices()[face * 3 + corner];
                geometry[fold.faces[face].vertex[corner]] = {v.x, v.y, v.z, v.nx, v.ny, v.nz};
            }
        std::array<float, 9> basis{};
        std::array<float, 24> material{};
        const auto uniforms = [&](const char *name, float *data) {
            const auto location = glGetUniformLocation(native.program, name);
            require(location >= 0, std::string("native control uniform missing: ") + name);
            glGetUniformfv(native.program, location, data);
        };
        uniforms("lightBasis", basis.data());
        for (unsigned row = 0; row < 3; ++row)
            std::copy_n(basis.data() + row * 3, 3, material.data() + row * 4);
        uniforms("lightBounds", material.data() + 12);
        uniforms("lightRange", material.data() + 16);
        uniforms("thickness", material.data() + 18);
        uniforms("shadowStrength", material.data() + 19);
        uniforms("shading", material.data() + 20);
        uniforms("opacity", material.data() + 21);
        uniforms("shapeScale", material.data() + 22);
        without_self.render(fold, source.texture, control);
        const auto noOcclusion = control.pixels();

        std::string wat = R"wat((module
        (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
        (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
        (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
        (import "hyprimate_window_worker_v3" "stage_handoff" (func $handoff (param i32 i32) (result i32)))
        (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
        (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
        (memory (export "memory") 1)
        (func (export "simulate") (result i32)
          (i32.or (call $job (i32.const 0))
            (i32.or (call $result (i32.const 600))
              (i32.or (call $pose (i32.const 640))
                (i32.or (call $stage (i32.const 0) (i32.const 1024) (i32.const 15000))
                  (i32.or (call $stage (i32.const 1) (i32.const 16384) (i32.const 96))
                    (i32.or (call $publication (i32.const 17000))
                      (call $handoff (i32.const 20000) (i32.const )wat";
        // The synthetic Move worker still has to fulfill the package's v3 handoff
        // contract, although this isolated rendering witness never consumes it.
        const auto handoffBytes = package.window_lifecycle->handoff_bytes.value_or(0);
        require(
            handoffBytes && handoffBytes <= 65536 - 20000, "fold handoff exceeds fixture memory");
        wat += std::to_string(handoffBytes);
        wat += R"wat()))))))))
    )wat";
        const auto data = [&](unsigned address, auto bytes) {
            constexpr std::string_view hex = "0123456789abcdef";
            wat += "(data (i32.const " + std::to_string(address) + ") \"";
            for (const auto byte : std::as_bytes(std::span{bytes})) {
                const auto u = std::to_integer<unsigned>(byte);
                wat += '\\';
                wat += hex[u >> 4];
                wat += hex[u & 15];
            }
            wat += "\")";
        };
        const HyprimateWindowWorkerResultV1 result{HyprimateWindowWorkerPose, 0};
        HyprimateWindowPoseResultV1 pose{};
        box(pose.bounds, {-PAD, -PAD, CW, CH});
        data(600, std::span{&result, 1});
        data(640, std::span{&pose, 1});
        data(1024, std::span{geometry});
        data(16384, std::span{material});
        wat += ')';
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasm_name_t message{};
            wasmtime_error_message(error, &message);
            const std::string text(message.data, message.size);
            wasm_name_delete(&message);
            wasmtime_error_delete(error);
            throw std::runtime_error(text);
        }
        package.wasm.assign(binary.data, binary.size);
        wasm_byte_vec_delete(&binary);
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), values, error, eglGetProcAddress);
        require(prepared, error);
        Instance instance;
        const bool allocated = instance.initialize(program, W, H, error);
        require(allocated, error);
        for (std::uint64_t tick = 1; tick <= 30; ++tick) {
            HyprimateWindowObservationV1 input{};
            input.tick = tick;
            input.event = HyprimateMove;
            input.phase = HyprimateWindowObserve;
            input.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                             : static_cast<std::uint32_t>(HyprimateMove);
            input.flags = HyprimateWindowMovementEnabled;
            if (tick == 1) input.flags |= HyprimateWindowEventEntry;
            input.delta_s = STEP;
            input.sample_s = STEP;
            input.scale = 1;
            box(input.body, CAPTURE);
            box(input.goal_body, CAPTURE);
            box(input.capture, CAPTURE);
            box(input.rest_capture, CAPTURE);
            box(input.screen, CAPTURE);
            box(input.work_area, CAPTURE);
            HyprimateWindowStepResultV1 observed{};
            const bool observedOk = instance.observe_window(input, values, observed, error);
            require(observedOk && observed.status == HyprimateWindowDraw, error);
            const Frame frame{.tick = tick, .event = Event::Move, .width = W, .height = H};
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            require(status != WindowProjectStatus::Error, error);
            const bool authorized = instance.authorize_worker_window(tick, pool, error);
            require(authorized, error);
            if (status != WindowProjectStatus::Staged) {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
                continue;
            }
            const bool drew =
                instance.render_window(source, target, WindowDrawMode::Owner, tick, error);
            require(drew, error);
            const auto *selected = instance.window_pose(WindowPoseSelection::Committed);
            require(selected != nullptr, "Paper owner draw did not commit its selected pose");
            const auto sourceTick = selected->frame.tick;
            const auto actual = package_image.pixels();
            unsigned darkened = 0, candidate_agrees = 0;
            for (std::size_t i = 0; i < actual.size(); ++i) {
                const int referenceDelta = int(noOcclusion[i][0]) - int(reference[i][0]);
                if (referenceDelta <= 6) continue;
                ++darkened;
                candidate_agrees += std::abs(int(actual[i][0]) - int(reference[i][0])) <= 3 &&
                                    int(noOcclusion[i][0]) - int(actual[i][0]) > 3;
            }
            save(directory / "fold-shadow-native.png", CW, CH, reference);
            save(directory / "fold-shadow-package.png", CW, CH, actual);
            save(directory / "fold-shadow-negative.png", CW, CH, noOcclusion);
            std::printf(
                "fold_self_shadow_pixels=%u agreeing_pixels=%u\n", darkened, candidate_agrees);
            require(darkened > 100 && 100ULL * candidate_agrees >= 98ULL * darkened,
                "fold did not demonstrate a matching self-shadow");
            const auto shapePixels = rounded_shape();
            const auto colorPixels = shape_color(shapePixels);
            const auto glassPixels = transparent_glass();
            const Image shapeImage(W, H, shapePixels);
            const Image colorImage(W, H, colorPixels);
            const Image glassImage(W, H, glassPixels);
            const Image matte(CW, CH);
            const Image glassOutput(CW, CH);
            const Source shapeSource{.texture = shapeImage.texture, .width = W, .height = H};
            const Source colorSource{.texture = colorImage.texture, .width = W, .height = H};
            const Source glassSource{.texture = glassImage.texture, .width = W, .height = H};
            const WindowMatteTarget matteTarget{
                .framebuffer = matte.fbo, .texture = matte.texture, .shape = &shapeSource};
            coverage_renderer.render(fold, colorImage.texture, control);
            const auto flatCoverage = control.pixels();

            std::string matte_error;
            require(
                instance.render_window_pair(
                    colorSource, target, WindowDrawMode::Replay, tick, &matteTarget, matte_error),
                "Paper colored shape matte replay: " + matte_error);
            const auto shapedMatte = matte.pixels();
            for (std::size_t pixel = 0; pixel < shapedMatte.size(); ++pixel) {
                const auto expected = flatCoverage[pixel][3];
                for (unsigned channel = 0; channel < 4; ++channel)
                    require(std::abs(int(shapedMatte[pixel][channel]) - int(expected)) <= 4,
                        "Paper matte lost selected depth, shape-red coverage, or opacity");
            }

            auto glass_target = target;
            glass_target.framebuffer = glassOutput.fbo;
            glass_target.texture = glassOutput.texture;
            matte_error.clear();
            const bool glassRendered = instance.render_window_pair(
                glassSource, glass_target, WindowDrawMode::Replay, tick, &matteTarget, matte_error);
            require(glassRendered, "Paper transparent-glass shape matte replay: " + matte_error);
            const auto glassColor = glassOutput.pixels();
            const auto glassMatte = matte.pixels();
            unsigned transparent_covered = 0;
            for (std::size_t pixel = 0; pixel < glassMatte.size(); ++pixel) {
                require(glassMatte[pixel] == shapedMatte[pixel],
                    "transparent color alpha incorrectly suppressed valid shape blur");
                if (glassMatte[pixel][0] > 0 && glassColor[pixel][3] == 0) ++transparent_covered;
            }
            require(transparent_covered > 0,
                "Paper transparent source had no matte-covered pixel with zero color alpha");
            const auto corner = static_cast<std::size_t>(PAD + 8) * CW + PAD + 8;
            const auto interior = static_cast<std::size_t>(PAD + H / 4) * CW + PAD + W / 4;
            require(glassMatte[corner] == Pixel{} && glassMatte[interior][0] > 0,
                "Paper rounded source corner hole or interior shape coverage was lost");
            const auto *committed = instance.window_pose(WindowPoseSelection::Committed);
            require(committed && committed->frame.tick == sourceTick,
                "Paper paired matte changed the selected worker pose");
            return;
        }
        throw std::runtime_error("fixed fold pose never reached an authorized draw");
    }

    int run(const char *manifest, const std::filesystem::path &out, unsigned mode) {
        auto package = load_package(manifest);
        require(bool(package), package ? "" : package.error());
        auto values = parameter_values(*package,
            mode == 0   ? "{}"
            : mode == 1 ? R"({"weight":0.15,"friction":0.85})"
            : mode == 2 ? R"({"weight":0.85,"friction":0.15})"
                        : R"({"weight":0.3,"friction":0.65,"shading":0.55})");
        require(bool(values), values ? "" : values.error());
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(*package), *values, error, eglGetProcAddress);
        require(prepared, error);
        const auto pool = make_window_worker_pool();
        require(bool(pool), "Paper worker pool unavailable");
        Instance instance;
        const bool allocated = instance.initialize(program, W, H, error);
        require(allocated, error);
        const auto print = specimen();
        const Image sourceImage(W, H, print), nativeImage(CW, CH), packageImage(CW, CH),
            control(CW, CH);
        const Source source{.texture = sourceImage.texture, .width = W, .height = H};
        const Target target{.framebuffer = packageImage.fbo,
            .texture = packageImage.texture,
            .width = CW,
            .height = CH,
            .domain = {-float(PAD) / W, -float(PAD) / H, float(CW) / W, float(CH) / H},
            .clear_before_render = true};
        require(std::filesystem::create_directories(out),
            "use a new directory for Paper replay evidence");
        save(out / "source.png", W, H, print);
        Native native;
        std::string no_self(paper_shader::FRAGMENT);
        const std::string expression = "shadow(surfacePosition,geometricNormal)";
        const auto where = no_self.find(expression);
        require(where != std::string::npos, "native shadow control expression changed");
        no_self.replace(where, expression.size(), "0.0");
        Native without_self(no_self);
        Native flat_coverage(FLAT_COVERAGE_FRAGMENT);
        PaperInteraction solver;
        PaperSurface surface;
        std::array<PaperSurface, 300> poses;
        PaperInteractionParams params{};
        if (mode == 1) {
            params.move = {.weight = .15F, .friction = .85F};
        } else if (mode == 2) {
            params.move = {.weight = .85F, .friction = .15F};
        } else if (mode == 3) {
            params.move = {.weight = .3F, .friction = .65F};
        }
        surface.shading = mode == 3 ? .55F : .7F;
        constexpr std::array offsets{Vec2{0, 0},
            Vec2{14, 9},
            Vec2{46, 25},
            Vec2{94, 47},
            Vec2{137, 66},
            Vec2{83, 42},
            Vec2{19, 9},
            Vec2{-27, -19},
            Vec2{-54, -36}};
        animation::Step begin{};
        begin.body = {100, 110, W, H};
        begin.capture = CAPTURE;
        (void)solver.advance(surface, params, begin);
        const PaperSurface initial = surface;
        unsigned compared = 0, missed = 0, self_witness = 0, desktop_witness = 0;
        std::uint64_t last_rendered = 0;
        double highest_mean = 0;
        bool complete = false, settled = false;
        bool desktop_matte_checked = false;
        for (std::uint64_t tick = 1; tick <= poses.size(); ++tick) {
            const auto to = offsets[std::min<std::size_t>(tick, offsets.size() - 1)];
            const auto from = offsets[std::min<std::size_t>(tick - 1, offsets.size() - 1)];
            const Box body{100 + to.x, 110 + to.y, W, H};
            const Box previous{100 + from.x, 110 + from.y, W, H};
            animation::Step step{};
            step.elapsed = STEP;
            step.event_seed = 41;
            step.body = body;
            step.capture = CAPTURE;
            if (tick < offsets.size())
                step.motion = animation::Motion{.from_body = previous,
                    .from_capture = CAPTURE,
                    .body = body,
                    .capture = CAPTURE,
                    .translated = true,
                    .sample_seconds = STEP};
            const bool active = solver.advance(surface, params, step);
            if (!active && !settled) {
                require(
                    surface.shadow_strength == 0 && surface.points.size() == initial.points.size(),
                    "settled Paper retains no shadow or missing points");
                for (std::size_t i = 0; i < surface.points.size(); ++i) {
                    const auto &a = surface.points[i].position;
                    const auto &b = initial.points[i].position;
                    require(a.x == b.x && a.y == b.y && a.z == b.z,
                        "settled Paper returns exactly to its initial mesh");
                }
                settled = true;
            }
            poses[tick - 1] = surface;
            HyprimateWindowObservationV1 input{};
            input.tick = tick;
            input.acquisition_seed = 37;
            input.event_seed = 41;
            input.event = HyprimateMove;
            input.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                             : static_cast<std::uint32_t>(HyprimateMove);
            input.phase = HyprimateWindowObserve;
            input.flags = HyprimateWindowMovementEnabled;
            if (tick == 1) input.flags |= HyprimateWindowEventEntry;
            input.delta_s = step.elapsed;
            input.sample_s = STEP;
            input.event_elapsed_s = (tick - 1) * STEP;
            input.requested_duration_s = 1;
            input.scale = 1;
            box(input.body, body);
            box(input.goal_body, body);
            box(input.capture, CAPTURE);
            box(input.rest_capture, CAPTURE);
            box(input.screen, {0, 0, 1280, 960});
            box(input.work_area, {0, 0, 1280, 960});
            if (step.motion) {
                input.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated;
                box(input.motion_from_body, previous);
                box(input.motion_from_capture, CAPTURE);
                box(input.motion_body, body);
                box(input.motion_capture, CAPTURE);
            }
            const Frame frame{.tick = tick,
                .seed = 37,
                .event = Event::Move,
                .elapsed = static_cast<float>(input.event_elapsed_s),
                .delta = static_cast<float>(input.delta_s),
                .duration = 1,
                .width = W,
                .height = H,
                .scale = 1};
            HyprimateWindowStepResultV1 result{};
            const bool observed = instance.observe_window(input, *values, result, error);
            require(observed && result.status == HyprimateWindowDraw, "Paper observe: " + error);
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            require(status != WindowProjectStatus::Error, "Paper project: " + error);
            if (status == WindowProjectStatus::Complete) {
                require(!active && settled && !instance.window_pose(WindowPoseSelection::Committed),
                    "worker completion must release the committed pose after native exact settle");
                complete = true;
                break;
            }
            const bool authorized = instance.authorize_worker_window(tick, *pool, error);
            require(authorized, "Paper authorize: " + error);
            if (status == WindowProjectStatus::Staged) {
                const auto *staged = instance.window_pose(WindowPoseSelection::Staged);
                require(staged && staged->tick == tick && staged->frame.tick < tick,
                    "missing matched Paper receipt");
                const std::uint64_t sourceTick = staged->frame.tick;
                require(sourceTick >= last_rendered && sourceTick > 0, "unordered Paper receipt");
                const bool drawn =
                    instance.render_window(source, target, WindowDrawMode::Owner, tick, error);
                require(drawn, "Paper owning draw: " + error);
                const auto *committed = instance.window_pose(WindowPoseSelection::Committed);
                require(committed && committed->frame.tick == sourceTick,
                    "missing committed Paper receipt");
                // BEGIN and the first ADVANCE have the same host frame tick, so
                // only later receipts unambiguously identify an integrated pose.
                if (sourceTick > 1 && sourceTick != last_rendered) {
                    const auto &reference = poses[sourceTick - 1];
                    native.render(reference, source.texture, nativeImage);
                    const auto a = nativeImage.pixels(), b = packageImage.pixels();
                    std::uint64_t total = 0;
                    unsigned max_error = 0, substantial = 0;
                    for (std::size_t i = 0; i < a.size(); ++i) {
                        unsigned local = 0;
                        for (unsigned k = 0; k < 4; ++k) {
                            const auto difference =
                                static_cast<unsigned>(std::abs(int(a[i][k]) - int(b[i][k])));
                            total += difference;
                            local = std::max(local, difference);
                        }
                        max_error = std::max(max_error, local);
                        substantial += local > 16;
                    }
                    const double mean = double(total) / (a.size() * 4);
                    highest_mean = std::max(highest_mean, mean);
                    ++compared;
                    if (sourceTick == 5 || sourceTick == 8 || sourceTick == 11) {
                        const auto stem = std::to_string(sourceTick);
                        save(out / (stem + "-native.png"), CW, CH, a);
                        save(out / (stem + "-package.png"), CW, CH, b);
                        without_self.render(reference, source.texture, control);
                        const auto noShadow = control.pixels();
                        auto no_desktop = reference;
                        no_desktop.shadow_strength = 0;
                        native.render(no_desktop, source.texture, control);
                        const auto ungrounded = control.pixels();
                        unsigned frame_desktop_witness = 0;
                        for (std::size_t i = 0; i < a.size(); ++i) {
                            self_witness += int(noShadow[i][0]) - int(a[i][0]) > 2;
                            const bool shadow = int(a[i][3]) - int(ungrounded[i][3]) > 2;
                            desktop_witness += shadow;
                            frame_desktop_witness += shadow;
                        }
                        if (!mode && !desktop_matte_checked && frame_desktop_witness > 0) {
                            verify_desktop_shadow_matte(instance,
                                source,
                                target,
                                tick,
                                sourceTick,
                                reference,
                                packageImage,
                                control,
                                flat_coverage);
                            desktop_matte_checked = true;
                        }
                    }
                    std::printf("tick=%llu mae=%.8f max=%u differing_pixels_gt16=%u\n",
                        static_cast<unsigned long long>(sourceTick),
                        mean,
                        max_error,
                        substantial);
                    require(mean < .75 && substantial <= a.size() / 400,
                        "Paper material exceeds RGBA8 error envelope");
                }
                last_rendered = sourceTick;
            } else if (tick > 2 && tick <= offsets.size() + 2)
                ++missed;
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        std::printf(
            "poses=%u warm_motion_misses=%u max_mae=%.8f self_shadow_pixels=%u "
            "desktop_shadow_pixels=%u complete=%d\n",
            compared,
            missed,
            highest_mean,
            self_witness,
            desktop_witness,
            int(complete));
        require(compared >= 20 && complete && settled && (mode || desktop_witness) &&
                    (mode || desktop_matte_checked),
            "fixture did not observe pose, exact release, and native desktop shadow contribution");
        for (const int tick : {5, 8, 11})
            require(std::filesystem::exists(out / (std::to_string(tick) + "-package.png")),
                "fixture missed a required live pose during async handoff");
        if (mode) {
            glUseProgram(0);
            return 0;
        }
        auto folded = load_package(manifest);
        require(bool(folded), folded ? "" : folded.error());
        require(folded->meshes.size() == 1 && folded->meshes.front().indices.size() == 3456 &&
                    *std::max_element(folded->meshes.front().indices.begin(),
                        folded->meshes.front().indices.end()) == 624,
            "shadow control requires the Paper package's 25 by 25 mesh");
        folded_witness(std::move(*folded),
            *values,
            *pool,
            source,
            target,
            nativeImage,
            packageImage,
            control,
            native,
            without_self,
            flat_coverage,
            out);
        // Native raster drawing leaves a program bound; do not leave a
        // pending-deletion binding for the next variant's GL state guard.
        glUseProgram(0);
        return 0;
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc != 3 && !(argc == 4 && std::string_view(argv[3]) == "--require-es30")) {
        std::fputs(
            "usage: shader-paper-package-material-replay effect.json output [--require-es30]\n",
            stderr);
        return 2;
    }
    const gl_harness::CContext context;
    if (!context.valid()) return 77;
    try {
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        std::printf("GL_VERSION=%s\n", glGetString(GL_VERSION));
        require(
            major == 3 && (argc == 3 || minor == 0), "required real GLES version not available");
        const std::filesystem::path out(argv[2]);
        run(argv[1], out / "flutter-default", 0);
        run(argv[1], out / "glide-default", 1);
        run(argv[1], out / "glide-custom", 2);
        return run(argv[1], out / "flutter-custom", 3);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}

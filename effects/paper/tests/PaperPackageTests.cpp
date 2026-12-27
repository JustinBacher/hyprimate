// Golden-image and behavioral package test suite for Paper (paper-worker, paper-resize,
// paper-crumple). Replaces the retired CPaperMaterial native GL oracle.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <wasmtime.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperCrumple.hpp"
#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperRenderMeshMath.hpp"

namespace {
    using namespace hyprimate;
    namespace s = hyprimate::shader;
    namespace w = hyprimate::wasm;
    using Pixel = std::array<unsigned char, 4>;

    constexpr int MOVE_W = 540, MOVE_H = 380, MOVE_PAD = 32;
    constexpr int MOVE_CW = MOVE_W + 2 * MOVE_PAD, MOVE_CH = MOVE_H + 2 * MOVE_PAD;
    constexpr Box MOVE_CAPTURE{0, 0, MOVE_W, MOVE_H};
    constexpr int CRUMPLE_W = 320, CRUMPLE_H = 240, CRUMPLE_PAD = 64;
    constexpr int CRUMPLE_CW = CRUMPLE_W + 2 * CRUMPLE_PAD,
                  CRUMPLE_CH = CRUMPLE_H + 2 * CRUMPLE_PAD;
    constexpr double DT = 1.0 / 60.0;

    void require(bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    }

    void put_box(double (&dst)[4], Box b) {
        dst[0] = b.x;
        dst[1] = b.y;
        dst[2] = b.w;
        dst[3] = b.h;
    }

    struct TargetImage {
        GLuint texture = 0, fbo = 0;
        int width, height;
        TargetImage(int w_val, int h_val, std::span<const Pixel> data = {})
            : width(w_val), height(h_val) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (!data.empty())
                glTexSubImage2D(
                    GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "incomplete Paper test framebuffer");
        }
        ~TargetImage() {
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &texture);
        }
        TargetImage(const TargetImage &) = delete;
        TargetImage &operator=(const TargetImage &) = delete;

        std::vector<Pixel> pixels() const {
            std::vector<Pixel> out(static_cast<std::size_t>(width) * height);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
            require(glGetError() == GL_NO_ERROR, "Paper test readback failed");
            return out;
        }
    };

    std::vector<std::uint8_t> to_bytes(std::span<const Pixel> pixels) {
        std::vector<std::uint8_t> out(pixels.size() * 4);
        std::memcpy(out.data(), pixels.data(), out.size());
        return out;
    }

    // Asymmetric print specimen with transparent interior notch, semi-transparent corner,
    // bright vertical stripe, and color gradients to expose orientation, alpha discard,
    // two-sided print, and shading regressions.
    std::vector<Pixel> move_specimen() {
        std::vector<Pixel> pixels(static_cast<std::size_t>(MOVE_W) * MOVE_H);
        for (int y = 0; y < MOVE_H; ++y)
            for (int x = 0; x < MOVE_W; ++x) {
                const bool notch = x >= 168 && x <= 270 && y >= 120 && y <= 235;
                const int alpha = notch ? 0 : (x < 86 && y > 218 ? 135 : 255);
                const bool stripe = x > 310 && x < 335 && y < 271;
                pixels[static_cast<std::size_t>(y) * MOVE_W + x] = {
                    static_cast<unsigned char>(
                        (stripe ? 245 : 48 + x * 155 / MOVE_W) * alpha / 255),
                    static_cast<unsigned char>((35 + y * 163 / MOVE_H) * alpha / 255),
                    static_cast<unsigned char>(
                        (stripe ? 40 : 210 - y * 123 / MOVE_H) * alpha / 255),
                    static_cast<unsigned char>(alpha)};
            }
        return pixels;
    }

    std::vector<Pixel> resize_specimen(int w_val, int h_val) {
        std::vector<Pixel> data(static_cast<std::size_t>(w_val) * h_val);
        for (int y = 0; y < h_val; ++y)
            for (int x = 0; x < w_val; ++x) {
                const int a = (x > w_val / 3 && x < w_val / 2 && y > h_val / 3 && y < 2 * h_val / 3)
                                  ? 0
                                  : 255;
                data[static_cast<std::size_t>(y) * w_val + x] = {
                    static_cast<unsigned char>((30 + 180 * x / w_val) * a / 255),
                    static_cast<unsigned char>((40 + 160 * y / h_val) * a / 255),
                    static_cast<unsigned char>((x > w_val * 3 / 4 ? 240 : 70) * a / 255),
                    static_cast<unsigned char>(a)};
            }
        return data;
    }

    std::vector<Pixel> crumple_specimen() {
        std::vector<Pixel> data(static_cast<std::size_t>(CRUMPLE_W) * CRUMPLE_H);
        for (int y = 0; y < CRUMPLE_H; ++y)
            for (int x = 0; x < CRUMPLE_W; ++x) {
                const int a = (x > CRUMPLE_W / 3 && x < CRUMPLE_W / 2 && y > CRUMPLE_H / 3 &&
                                  y < 2 * CRUMPLE_H / 3)
                                  ? 0
                                  : (x < 40 && y > 150 ? 135 : 255);
                data[static_cast<std::size_t>(y) * CRUMPLE_W + x] = {
                    static_cast<unsigned char>((30 + 180 * x / CRUMPLE_W) * a / 255),
                    static_cast<unsigned char>((40 + 160 * y / CRUMPLE_H) * a / 255),
                    static_cast<unsigned char>((x > 3 * CRUMPLE_W / 4 ? 240 : 70) * a / 255),
                    static_cast<unsigned char>(a)};
            }
        return data;
    }

    std::vector<Pixel> rounded_shape() {
        constexpr int radius = 48;
        std::vector<Pixel> pixels(static_cast<std::size_t>(MOVE_W) * MOVE_H);
        for (int y = 0; y < MOVE_H; ++y)
            for (int x = 0; x < MOVE_W; ++x) {
                const int cx = std::clamp(x, radius, MOVE_W - radius - 1);
                const int cy = std::clamp(y, radius, MOVE_H - radius - 1);
                const bool inside = (x - cx) * (x - cx) + (y - cy) * (y - cy) <= radius * radius;
                const auto red = static_cast<unsigned char>(inside ? 64 + x * 160 / MOVE_W : 0);
                pixels[static_cast<std::size_t>(y) * MOVE_W + x] = {red, 17, 239, 255};
            }
        return pixels;
    }

    std::vector<Pixel> shape_color(const std::vector<Pixel> &shape) {
        std::vector<Pixel> pixels(static_cast<std::size_t>(MOVE_W) * MOVE_H);
        for (int y = 0; y < MOVE_H; ++y)
            for (int x = 0; x < MOVE_W; ++x) {
                const auto alpha = shape[static_cast<std::size_t>(y) * MOVE_W + x][0];
                pixels[static_cast<std::size_t>(y) * MOVE_W + x] = {
                    static_cast<unsigned char>(alpha * (24 + x * 170 / MOVE_W) / 255),
                    static_cast<unsigned char>(alpha * (205 - y * 150 / MOVE_H) / 255),
                    static_cast<unsigned char>(
                        alpha * (35 + (x + y) * 150 / (MOVE_W + MOVE_H)) / 255),
                    alpha};
            }
        return pixels;
    }

    std::vector<Pixel> transparent_glass() {
        std::vector<Pixel> pixels(static_cast<std::size_t>(MOVE_W) * MOVE_H);
        for (auto &pixel : pixels) pixel = {231, 13, 197, 0};
        return pixels;
    }

    struct GoldenVerifier {
        std::filesystem::path dir;
        bool generate = false;
        bool es30 = false;
        bool report_only = false;

        void check(
            const std::string &name, unsigned width, unsigned height, std::span<const Pixel> rgba) {
            const auto path = dir / (name + ".png");
            const auto bytes = to_bytes(rgba);
            std::string error;
            if (generate) {
                require(
                    golden_image::save_rgba_png(path, width, height, bytes.data(), error), error);
                std::printf("  generated %s (%ux%u)\n", path.filename().c_str(), width, height);
                return;
            }
            unsigned expected_w = 0, expected_h = 0;
            std::vector<std::uint8_t> expected;
            require(
                golden_image::load_rgba_png(path, expected_w, expected_h, expected, error), error);
            require(
                expected_w == width && expected_h == height, name + ": golden dimension mismatch");
            const golden_image::Tolerance tol =
                es30 ? golden_image::Tolerance{.max_delta = 0,
                           .mean_delta = 0.0,
                           .outlier_threshold = 0,
                           .max_outliers = 0,
                           .exact_alpha = true}
                     : golden_image::Tolerance{.max_delta = 255,
                           .mean_delta = 0.25,
                           .outlier_threshold = 16,
                           .max_outliers = static_cast<std::size_t>(width) * height / 800,
                           .exact_alpha = false};
            const auto cmp = golden_image::compare_rgba(expected.data(),
                bytes.data(),
                static_cast<std::size_t>(width) * height,
                tol.outlier_threshold);
            std::printf("  [golden] %-22s max=%3d mean=%.4f outliers(>%d)=%zu/%zu alpha_err=%zu\n",
                name.c_str(),
                cmp.max_delta,
                cmp.mean_delta,
                tol.outlier_threshold,
                cmp.outliers,
                tol.max_outliers,
                cmp.alpha_errors);
            if (!report_only) {
                const bool ok =
                    cmp.max_delta <= tol.max_delta && cmp.mean_delta <= tol.mean_delta &&
                    cmp.outliers <= tol.max_outliers && (!tol.exact_alpha || cmp.alpha_errors == 0);
                require(ok,
                    name + ": golden mismatch (max=" + std::to_string(cmp.max_delta) +
                        " mean=" + std::to_string(cmp.mean_delta) +
                        " outliers=" + std::to_string(cmp.outliers) + ")");
            }
        }
    };

    void settle_worker_step(bool initial = false) {
        std::this_thread::sleep_for(std::chrono::milliseconds{initial ? 80 : 25});
    }

    // Build the exact 24-float PaperMaterial uniform block from a PaperSurface (matching
    // effects/paper/paper-worker/simulation.cpp without depending on retired CPaperMaterial).
    std::array<float, 24> build_material_block(const PaperSurface &surface, const Box &capture) {
        const Vec3 light = paper_render_mesh_math::normalized({-.32, -.42, 1});
        const Vec3 right = paper_render_mesh_math::normalized({light.z, 0, -light.x});
        const Vec3 up = paper_render_mesh_math::cross(light, right);
        const double shape =
            std::sqrt(capture.w / capture.h) / std::sqrt(surface.size.x / surface.size.y);
        Vec3 low{std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity()};
        Vec3 high{-low.x, -low.y, -low.z};
        for (const auto &face : surface.faces)
            for (const unsigned idx : face.vertex) {
                const auto p = surface.points[idx].position;
                const Vec3 scaled{p.x * shape, p.y / shape, p.z};
                const Vec3 proj{paper_render_mesh_math::dot(right, scaled),
                    paper_render_mesh_math::dot(up, scaled),
                    paper_render_mesh_math::dot(light, scaled)};
                low.x = std::min(low.x, proj.x);
                low.y = std::min(low.y, proj.y);
                low.z = std::min(low.z, proj.z);
                high.x = std::max(high.x, proj.x);
                high.y = std::max(high.y, proj.y);
                high.z = std::max(high.z, proj.z);
            }
        const double pad = std::max(.01, static_cast<double>(surface.thickness) * 4);
        return {static_cast<float>(right.x),
            static_cast<float>(right.y),
            static_cast<float>(right.z),
            0.F,
            static_cast<float>(up.x),
            static_cast<float>(up.y),
            static_cast<float>(up.z),
            0.F,
            static_cast<float>(light.x),
            static_cast<float>(light.y),
            static_cast<float>(light.z),
            0.F,
            static_cast<float>((low.x + high.x) * .5),
            static_cast<float>((low.y + high.y) * .5),
            static_cast<float>((high.x - low.x) * .5 + pad),
            static_cast<float>((high.y - low.y) * .5 + pad),
            static_cast<float>(low.z - pad),
            static_cast<float>(high.z + pad),
            std::max(.0001F, surface.thickness),
            static_cast<float>(std::clamp(surface.shadow_strength, 0.0, 1.0)) * .18F,
            std::clamp(surface.shading, 0.F, 1.F),
            std::clamp(surface.opacity, 0.F, 1.F),
            static_cast<float>(shape),
            static_cast<float>(1.0 / shape)};
    }

    // Synthetic WAT worker that publishes fixed geometry + PaperMaterial UBO through the real
    // paper-worker shaders. Used to prove self-occlusion and shape-matte behavior directly.
    std::vector<Pixel> render_synthetic_fold(s::Package package,
        const s::Values &values,
        w::WindowWorkerPool &pool,
        const std::array<std::array<float, 6>, 625> &geometry,
        const std::array<float, 24> &material,
        const s::Source &source,
        const s::Target &target,
        const TargetImage &output,
        std::vector<Pixel> *out_shaped_matte = nullptr,
        std::vector<Pixel> *out_glass_matte = nullptr,
        std::vector<Pixel> *out_glass_color = nullptr) {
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
        const auto handoff_bytes = package.window_lifecycle->handoff_bytes.value_or(0);
        require(handoff_bytes && handoff_bytes <= 65536 - 20000, "fold handoff exceeds memory");
        wat += std::to_string(handoff_bytes);
        wat += R"wat()))))))))
        )wat";
        const auto append_data = [&](unsigned address, auto bytes) {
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
        put_box(pose.bounds, {-MOVE_PAD, -MOVE_PAD, MOVE_CW, MOVE_CH});
        append_data(600, std::span{&result, 1});
        append_data(640, std::span{&pose, 1});
        append_data(1024, std::span{geometry});
        append_data(16384, std::span{material});
        wat += ')';

        wasm_byte_vec_t binary{};
        if (auto *err = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasm_name_t msg{};
            wasmtime_error_message(err, &msg);
            const std::string text(msg.data, msg.size);
            wasm_name_delete(&msg);
            wasmtime_error_delete(err);
            throw std::runtime_error(text);
        }
        package.wasm.assign(binary.data, binary.size);
        wasm_byte_vec_delete(&binary);

        s::Program program;
        std::string error;
        require(
            program.initialize_window(std::move(package), values, error, eglGetProcAddress), error);
        s::Instance instance;
        require(instance.initialize(program, MOVE_W, MOVE_H, error), error);

        for (std::uint64_t tick = 1; tick <= 30; ++tick) {
            HyprimateWindowObservationV1 input{};
            input.tick = tick;
            input.event = HyprimateMove;
            input.phase = HyprimateWindowObserve;
            input.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                             : static_cast<std::uint32_t>(HyprimateMove);
            input.flags = HyprimateWindowMovementEnabled |
                          (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
            input.delta_s = DT;
            input.sample_s = DT;
            input.scale = 1;
            put_box(input.body, MOVE_CAPTURE);
            put_box(input.goal_body, MOVE_CAPTURE);
            put_box(input.capture, MOVE_CAPTURE);
            put_box(input.rest_capture, MOVE_CAPTURE);
            put_box(input.screen, MOVE_CAPTURE);
            put_box(input.work_area, MOVE_CAPTURE);

            HyprimateWindowStepResultV1 observed{};
            require(instance.observe_window(input, values, observed, error) &&
                        observed.status == HyprimateWindowDraw,
                "fold observe: " + error);
            const s::Frame frame{
                .tick = tick, .event = s::Event::Move, .width = MOVE_W, .height = MOVE_H};
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            require(status != s::WindowProjectStatus::Error, "fold project: " + error);
            require(
                instance.authorize_worker_window(tick, pool, error), "fold authorize: " + error);
            if (status != s::WindowProjectStatus::Staged) {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
                continue;
            }
            require(instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                "fold owner draw: " + error);
            const auto *committed = instance.window_pose(s::WindowPoseSelection::Committed);
            require(committed != nullptr, "fold owner draw did not commit pose");
            const auto source_tick = committed->frame.tick;
            auto rendered = output.pixels();

            if (out_shaped_matte && out_glass_matte && out_glass_color) {
                const auto shape_pixels = rounded_shape();
                const auto color_pixels = shape_color(shape_pixels);
                const auto glass_pixels = transparent_glass();
                const TargetImage shape_img(MOVE_W, MOVE_H, shape_pixels);
                const TargetImage color_img(MOVE_W, MOVE_H, color_pixels);
                const TargetImage glass_img(MOVE_W, MOVE_H, glass_pixels);
                const TargetImage matte(MOVE_CW, MOVE_CH);
                const TargetImage glass_out(MOVE_CW, MOVE_CH);
                const s::Source shape_src{
                    .texture = shape_img.texture, .width = MOVE_W, .height = MOVE_H};
                const s::Source color_src{
                    .texture = color_img.texture, .width = MOVE_W, .height = MOVE_H};
                const s::Source glass_src{
                    .texture = glass_img.texture, .width = MOVE_W, .height = MOVE_H};
                const s::WindowMatteTarget matte_target{
                    .framebuffer = matte.fbo, .texture = matte.texture, .shape = &shape_src};

                std::string matte_err;
                require(instance.render_window_pair(color_src,
                            target,
                            s::WindowDrawMode::Replay,
                            tick,
                            &matte_target,
                            matte_err),
                    "fold colored shape matte: " + matte_err);
                *out_shaped_matte = matte.pixels();

                auto glass_target = target;
                glass_target.framebuffer = glass_out.fbo;
                glass_target.texture = glass_out.texture;
                matte_err.clear();
                require(instance.render_window_pair(glass_src,
                            glass_target,
                            s::WindowDrawMode::Replay,
                            tick,
                            &matte_target,
                            matte_err),
                    "fold transparent-glass shape matte: " + matte_err);
                *out_glass_color = glass_out.pixels();
                *out_glass_matte = matte.pixels();
                const auto *after = instance.window_pose(s::WindowPoseSelection::Committed);
                require(after && after->frame.tick == source_tick,
                    "fold paired matte mutated selected worker pose");
            }
            return rendered;
        }
        throw std::runtime_error("synthetic fold pose never reached an authorized draw");
    }

    void test_move_and_fold_witness(
        const char *worker_manifest, w::WindowWorkerPool &pool, GoldenVerifier &goldens) {
        const auto print = move_specimen();
        const TargetImage source_img(MOVE_W, MOVE_H, print);
        const TargetImage package_img(MOVE_CW, MOVE_CH);
        const s::Source source{.texture = source_img.texture, .width = MOVE_W, .height = MOVE_H};
        const s::Target target{.framebuffer = package_img.fbo,
            .texture = package_img.texture,
            .width = MOVE_CW,
            .height = MOVE_CH,
            .domain = {-float(MOVE_PAD) / MOVE_W,
                -float(MOVE_PAD) / MOVE_H,
                float(MOVE_CW) / MOVE_W,
                float(MOVE_CH) / MOVE_H},
            .clear_before_render = true};

        constexpr std::array offsets{Vec2{0, 0},
            Vec2{14, 9},
            Vec2{46, 25},
            Vec2{94, 47},
            Vec2{137, 66},
            Vec2{83, 42},
            Vec2{19, 9},
            Vec2{-27, -19},
            Vec2{-54, -36}};

        const auto run_move = [&](const std::string &golden_name,
                                  const char *json_params,
                                  bool check_desktop_matte,
                                  bool check_isolation) {
            auto package = s::load_package(worker_manifest);
            require(bool(package), package ? "" : package.error());
            require(package->supports(s::Event::Move) && !package->supports(s::Event::Resize) &&
                        package->window_lifecycle && package->window_lifecycle->worker_version == 3,
                "paper-worker manifest contract mismatch");
            auto values = s::parameter_values(*package, json_params);
            require(bool(values), values ? "" : values.error());

            s::Program program;
            std::string error;
            require(
                program.initialize_window(std::move(*package), *values, error, eglGetProcAddress),
                error);
            s::Instance instance;
            require(instance.initialize(program, MOVE_W, MOVE_H, error), error);
            instance.profile_wasm(true);

            s::Instance secondary;
            if (check_isolation) require(secondary.initialize(program, 240, 180, error), error);

            bool captured = false, complete = false, desktop_matte_ok = false;
            std::uint64_t last_rendered = 0;

            for (std::uint64_t tick = 1; tick <= 240; ++tick) {
                const auto to = offsets[std::min<std::size_t>(tick, offsets.size() - 1)];
                const auto from = offsets[std::min<std::size_t>(tick - 1, offsets.size() - 1)];
                const Box body{100 + to.x, 110 + to.y, MOVE_W, MOVE_H};
                const Box previous{100 + from.x, 110 + from.y, MOVE_W, MOVE_H};

                HyprimateWindowObservationV1 input{};
                input.tick = tick;
                input.acquisition_seed = 37;
                input.event_seed = 41;
                input.event = HyprimateMove;
                input.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                                 : static_cast<std::uint32_t>(HyprimateMove);
                input.phase = HyprimateWindowObserve;
                input.flags = HyprimateWindowMovementEnabled |
                              (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                input.delta_s = DT;
                input.sample_s = DT;
                input.event_elapsed_s = (tick - 1) * DT;
                input.requested_duration_s = 1;
                input.scale = 1;
                put_box(input.body, body);
                put_box(input.goal_body, body);
                put_box(input.capture, MOVE_CAPTURE);
                put_box(input.rest_capture, MOVE_CAPTURE);
                put_box(input.screen, {0, 0, 1280, 960});
                put_box(input.work_area, {0, 0, 1280, 960});
                if (tick < offsets.size()) {
                    input.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated;
                    put_box(input.motion_from_body, previous);
                    put_box(input.motion_from_capture, MOVE_CAPTURE);
                    put_box(input.motion_body, body);
                    put_box(input.motion_capture, MOVE_CAPTURE);
                }

                HyprimateWindowStepResultV1 obs{};
                require(instance.observe_window(input, *values, obs, error) &&
                            obs.status == HyprimateWindowDraw,
                    "Move observe: " + error);
                const s::Frame frame{.tick = tick,
                    .seed = 37,
                    .event = s::Event::Move,
                    .elapsed = static_cast<float>(input.event_elapsed_s),
                    .delta = static_cast<float>(DT),
                    .duration = 1,
                    .width = MOVE_W,
                    .height = MOVE_H,
                    .scale = 1};
                input.phase = HyprimateWindowProject;
                input.delta_s = 0;
                const auto status = instance.project_worker_window(input, frame, error);
                require(status != s::WindowProjectStatus::Error, "Move project: " + error);
                if (status == s::WindowProjectStatus::Complete) {
                    require(!instance.window_pose(s::WindowPoseSelection::Committed),
                        "Move completion retained committed pose");
                    complete = true;
                    break;
                }
                require(instance.authorize_worker_window(tick, pool, error),
                    "Move authorize: " + error);

                if (status == s::WindowProjectStatus::Staged) {
                    const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
                    require(staged && staged->tick == tick, "missing Move staged pose");
                    const auto source_tick = staged->frame.tick;
                    const auto serial = instance.window_worker_serial(true);
                    require(source_tick >= last_rendered, "unordered Move receipt");

                    require(instance.render_window(
                                source, target, s::WindowDrawMode::Owner, tick, error),
                        "Move owner draw: " + error);
                    const auto pixels = package_img.pixels();

                    if (source_tick == 8 && serial == 9 && !captured) {
                        goldens.check(golden_name, MOVE_CW, MOVE_CH, pixels);
                        const auto uploads = instance.statistics().upload_bytes;
                        const auto host_calls = instance.wasm_statistics().host_calls;
                        require(instance.render_window(
                                    source, target, s::WindowDrawMode::Replay, tick, error),
                            "Move Replay draw: " + error);
                        require(instance.statistics().upload_bytes == uploads &&
                                    instance.wasm_statistics().host_calls == host_calls &&
                                    package_img.pixels() == pixels,
                            "Move Replay mutated image or advanced guest");

                        if (check_desktop_matte) {
                            const auto shape_pixels = rounded_shape();
                            const TargetImage shape_img(MOVE_W, MOVE_H, shape_pixels);
                            const TargetImage matte(MOVE_CW, MOVE_CH);
                            const s::Source shape_src{
                                .texture = shape_img.texture, .width = MOVE_W, .height = MOVE_H};
                            const s::WindowMatteTarget matte_target{.framebuffer = matte.fbo,
                                .texture = matte.texture,
                                .shape = &shape_src};
                            std::string matte_err;
                            require(instance.render_window_pair(source,
                                        target,
                                        s::WindowDrawMode::Replay,
                                        tick,
                                        &matte_target,
                                        matte_err),
                                "Move desktop-shadow matte: " + matte_err);
                            const auto matte_pixels = matte.pixels();
                            unsigned shadow_only = 0;
                            unsigned matte_covered = 0;
                            for (std::size_t i = 0; i < pixels.size(); ++i) {
                                if (matte_pixels[i][0] > 0) ++matte_covered;
                                if (pixels[i][3] > 3 && matte_pixels[i][3] == 0) ++shadow_only;
                            }
                            require(shadow_only > 100 && matte_covered > 10000,
                                "Move desktop-shadow exclusion failed (shadow_only=" +
                                    std::to_string(shadow_only) +
                                    " matte_covered=" + std::to_string(matte_covered) + ")");
                            desktop_matte_ok = true;
                        }
                        captured = true;
                    }
                    last_rendered = source_tick;
                }
                if (tick <= 12)
                    settle_worker_step();
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds{4});
            }
            require(
                captured && complete, golden_name + ": missed deterministic tick 8 or completion");
            if (check_desktop_matte)
                require(desktop_matte_ok, golden_name + ": desktop shadow matte not verified");
            if (check_isolation) secondary.release();
        };

        run_move("move-flutter-default", "{}", true, true);
        run_move(
            "move-glide-custom", R"({"weight":0.85,"friction":0.15,"shading":0.55})", false, false);

        auto base_pkg = s::load_package(worker_manifest);
        require(bool(base_pkg), base_pkg ? "" : base_pkg.error());
        require(base_pkg->meshes.size() == 1 && base_pkg->meshes.front().indices.size() == 3456 &&
                    *std::max_element(base_pkg->meshes.front().indices.begin(),
                        base_pkg->meshes.front().indices.end()) == 624,
            "paper-worker mesh layout mismatch");
        auto values = s::parameter_values(*base_pkg, "{}");
        require(bool(values), values ? "" : values.error());

        PaperInteraction generator;
        PaperSurface fold;
        animation::Step step{};
        step.body = step.capture = MOVE_CAPTURE;
        (void)generator.advance(fold, PaperInteractionParams{}, step);

        constexpr std::array<unsigned, 4> receiver{0, 24, 624, 600};
        constexpr std::array<unsigned, 4> caster{26, 30, 130, 126};
        constexpr std::array caster_corners{
            Vec2{-.33, -.18}, Vec2{-.03, -.18}, Vec2{-.03, .18}, Vec2{-.33, .18}};
        for (std::size_t i = 0; i < caster.size(); ++i)
            fold.points[caster[i]].position = {caster_corners[i].x, caster_corners[i].y, .22};

        fold.opacity = .75F;
        fold.shadow_strength = .65;

        const auto make_fold_geometry = [&](const PaperSurface &surf) {
            std::array<std::array<float, 6>, 625> geom{};
            for (const auto &face : surf.faces) {
                const Vec3 fn = paper_render_mesh_math::normalized(paper_render_mesh_math::cross(
                    paper_render_mesh_math::subtract(
                        surf.points[face.vertex[1]].position, surf.points[face.vertex[0]].position),
                    paper_render_mesh_math::subtract(surf.points[face.vertex[2]].position,
                        surf.points[face.vertex[0]].position)));
                for (const unsigned idx : face.vertex) {
                    const auto p = surf.points[idx].position;
                    geom[idx] = {static_cast<float>(p.x),
                        static_cast<float>(p.y),
                        static_cast<float>(p.z),
                        static_cast<float>(fn.x),
                        static_cast<float>(fn.y),
                        static_cast<float>(fn.z)};
                }
            }
            return geom;
        };

        fold.faces.clear();
        auto two_panel_pkg = *base_pkg;
        two_panel_pkg.meshes.front().indices.clear();
        for (const auto &panel : {receiver, caster}) {
            fold.faces.push_back({{panel[0], panel[1], panel[2]}, {}});
            fold.faces.push_back({{panel[0], panel[2], panel[3]}, {}});
            two_panel_pkg.meshes.front().indices.insert(two_panel_pkg.meshes.front().indices.end(),
                {panel[0], panel[1], panel[2], panel[0], panel[2], panel[3]});
        }
        const auto two_panel_geom = make_fold_geometry(fold);
        const auto two_panel_mat = build_material_block(fold, MOVE_CAPTURE);
        std::vector<Pixel> shaped_matte, glass_matte, glass_color;
        const auto shadowed = render_synthetic_fold(std::move(two_panel_pkg),
            *values,
            pool,
            two_panel_geom,
            two_panel_mat,
            source,
            target,
            package_img,
            &shaped_matte,
            &glass_matte,
            &glass_color);
        goldens.check("fold-self-shadow", MOVE_CW, MOVE_CH, shadowed);
        goldens.check("fold-shape-matte", MOVE_CW, MOVE_CH, shaped_matte);

        PaperSurface receiver_only = fold;
        receiver_only.faces.clear();
        receiver_only.faces.push_back({{receiver[0], receiver[1], receiver[2]}, {}});
        receiver_only.faces.push_back({{receiver[0], receiver[2], receiver[3]}, {}});
        auto single_panel_pkg = *base_pkg;
        single_panel_pkg.meshes.front().indices = {
            receiver[0], receiver[1], receiver[2], receiver[0], receiver[2], receiver[3]};
        const auto unshadowed = render_synthetic_fold(std::move(single_panel_pkg),
            *values,
            pool,
            make_fold_geometry(receiver_only),
            two_panel_mat,
            source,
            target,
            package_img);
        unsigned darkened_receiver = 0;
        for (std::size_t i = 0; i < shadowed.size(); ++i) {
            if (unshadowed[i][3] > 0 && shadowed[i][3] == unshadowed[i][3] &&
                int(unshadowed[i][0]) - int(shadowed[i][0]) > 6)
                ++darkened_receiver;
        }
        require(darkened_receiver > 100,
            "folded caster did not darken receiver via self-shadow (darkened=" +
                std::to_string(darkened_receiver) + ")");

        unsigned transparent_covered = 0;
        for (std::size_t i = 0; i < glass_matte.size(); ++i) {
            require(glass_matte[i] == shaped_matte[i],
                "transparent-glass alpha incorrectly suppressed valid shape matte");
            if (glass_matte[i][0] > 0 && glass_color[i][3] == 0) ++transparent_covered;
        }
        require(transparent_covered > 1000,
            "transparent-glass source had insufficient matte-covered pixels");
        const auto corner = static_cast<std::size_t>(MOVE_PAD + 8) * MOVE_CW + MOVE_PAD + 8;
        const auto interior =
            static_cast<std::size_t>(MOVE_PAD + MOVE_H / 4) * MOVE_CW + MOVE_PAD + MOVE_W / 4;
        require(glass_matte[corner] == Pixel{} && glass_matte[interior][0] > 0,
            "rounded source corner hole or interior shape coverage was lost");

        std::printf(
            "Move + folded self-shadow + shape matte passed (darkened=%u)\n", darkened_receiver);
    }

    void test_resize_goldens(
        const char *resize_manifest, w::WindowWorkerPool &pool, GoldenVerifier &goldens) {
        constexpr std::array<Box, 8> trace{{{100, 100, 320, 240},
            {100, 100, 335, 250},
            {90, 100, 354, 260},
            {90, 95, 328, 244},
            {100, 105, 310, 228},
            {100, 105, 342, 249},
            {100, 105, 360, 260},
            {100, 105, 350, 255}}};

        const auto run_case = [&](const std::string &golden_name, bool custom, double scale) {
            auto package = s::load_package(resize_manifest);
            require(bool(package), package ? "" : package.error());
            require(package->supports(s::Event::Resize) && !package->supports(s::Event::Move) &&
                        package->window_lifecycle && package->window_lifecycle->worker_version == 3,
                "paper-resize manifest contract mismatch");
            auto values = s::parameter_values(*package,
                custom
                    ? R"({"weight":0.25,"friction":0.35,"resize_fold_intensity":0.8,"resize_curl_intensity":0.7,"resize_crease_density":0.3,"stiffness":0.4,"inertia":0.6,"settle_damping":0.7,"shading":0.55})"
                    : "{}");
            require(bool(values), values ? "" : values.error());

            s::Program program;
            std::string error;
            require(
                program.initialize_window(std::move(*package), *values, error, eglGetProcAddress),
                error);
            s::Instance instance;
            require(instance.initialize(program, 320, 240, error), error);
            instance.profile_wasm(true);

            PaperInteraction solver;
            PaperSurface surface;
            PaperInteractionParams params{};
            params.stiffness = .75F;
            params.inertia = .45F;
            params.settle_damping = .8F;
            params.move = {.weight = .45F, .friction = .55F};
            params.resize = {.fold_intensity = .6F, .curl_intensity = .45F, .crease_density = .5F};
            if (custom) {
                params.stiffness = .4F;
                params.inertia = .6F;
                params.settle_damping = .7F;
                params.move = {.weight = .25F, .friction = .35F};
                params.resize = {
                    .fold_intensity = .8F, .curl_intensity = .7F, .crease_density = .3F};
            }

            std::vector<PaperSurface> refs(20);
            std::vector<Box> captures(20);
            PaperSurface begin_surface;
            bool captured = false;

            for (std::uint64_t tick = 1; tick <= 12; ++tick) {
                auto previous = trace[std::min<std::size_t>(tick - 1, trace.size() - 1)];
                auto body = trace[std::min<std::size_t>(tick, trace.size() - 1)];
                if (scale != 1.0) {
                    previous.x += .25;
                    previous.y += .5;
                    previous.w += .25;
                    previous.h += .5;
                    body.x += .25;
                    body.y += .5;
                    body.w += .25;
                    body.h += .5;
                }
                const Box capture{0, 0, body.w, body.h};
                const Box old_capture{0, 0, previous.w, previous.h};
                const bool moving = tick < trace.size();

                animation::Step step{};
                step.elapsed = DT;
                step.event_seed = 41;
                step.body = body;
                step.capture = capture;
                if (moving)
                    step.motion = animation::Motion{.from_body = previous,
                        .from_capture = old_capture,
                        .body = body,
                        .capture = capture,
                        .translated = previous.x != body.x || previous.y != body.y,
                        .resized = true,
                        .capture_changed = true,
                        .sample_seconds = DT};
                if (tick == 1) {
                    auto initial = step;
                    initial.elapsed = 0;
                    initial.motion.reset();
                    (void)solver.advance(surface, params, initial);
                    begin_surface = surface;
                }
                (void)solver.advance(surface, params, step);
                refs[tick] = surface;
                captures[tick] = capture;

                HyprimateWindowObservationV1 o{};
                o.tick = tick;
                o.acquisition_seed = 37;
                o.event_seed = 41;
                o.event = HyprimateResize;
                o.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                             : static_cast<std::uint32_t>(HyprimateResize);
                o.phase = HyprimateWindowObserve;
                o.flags = HyprimateWindowMovementEnabled |
                          (moving ? static_cast<unsigned>(HyprimateWindowResizeHeld) : 0U) |
                          (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                o.delta_s = DT;
                o.event_elapsed_s = tick * DT;
                o.requested_duration_s = 1;
                o.scale = scale;
                put_box(o.body, body);
                put_box(o.capture, capture);
                put_box(o.goal_body, body);
                put_box(o.rest_capture, capture);
                put_box(o.screen, {0, 0, 1280, 960});
                put_box(o.work_area, {0, 0, 1280, 960});
                if (moving) {
                    o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowResized |
                                     HyprimateWindowCaptureChanged;
                    if (step.motion->translated) o.motion_flags |= HyprimateWindowTranslated;
                    o.sample_s = DT;
                    put_box(o.motion_from_body, previous);
                    put_box(o.motion_from_capture, old_capture);
                    put_box(o.motion_body, body);
                    put_box(o.motion_capture, capture);
                }

                HyprimateWindowStepResultV1 obs{};
                require(instance.observe_window(o, *values, obs, error) &&
                            obs.status == HyprimateWindowDraw,
                    "Resize observe: " + error);
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const s::Frame frame{.tick = tick,
                    .event = s::Event::Resize,
                    .elapsed = float(tick * DT),
                    .delta = float(DT),
                    .duration = 1,
                    .width = float(body.w),
                    .height = float(body.h),
                    .scale = float(scale)};
                const auto status = instance.project_worker_window(o, frame, error);
                require(status != s::WindowProjectStatus::Error, "Resize project: " + error);
                require(instance.authorize_worker_window(tick, pool, error),
                    "Resize authorize: " + error);

                if (status == s::WindowProjectStatus::Staged) {
                    const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
                    const auto selected_tick = pose->frame.tick;
                    const auto staged_serial = instance.window_worker_serial(true);
                    const auto &ref_surface =
                        staged_serial == 1 ? begin_surface : refs[selected_tick];
                    const auto expected_bounds = paper_bounds(ref_surface, captures[selected_tick]);
                    const std::array expected{
                        expected_bounds.x, expected_bounds.y, expected_bounds.w, expected_bounds.h};
                    for (unsigned i = 0; i < 4; ++i)
                        require(std::abs(expected[i] - pose->pose.bounds[i]) < .002,
                            "Resize bounds mismatch against PaperBounds");

                    if (selected_tick == 6 && staged_serial == 7 && !captured) {
                        const double receipt_dev_w = pose->frame.width * scale;
                        const double receipt_dev_h = pose->frame.height * scale;
                        const double offset_x = (pose->frame.window_capture[0] - capture.x) * scale;
                        const double offset_y = (pose->frame.window_capture[1] - capture.y) * scale;
                        const int w_px = static_cast<int>(std::ceil(receipt_dev_w));
                        const int h_px = static_cast<int>(std::ceil(receipt_dev_h));
                        const int cw = w_px + 2 * MOVE_PAD, ch = h_px + 2 * MOVE_PAD;
                        const TargetImage src_img(w_px, h_px, resize_specimen(w_px, h_px));
                        const TargetImage out_img(cw, ch);
                        const s::Source src{.texture = src_img.texture,
                            .width = static_cast<unsigned>(w_px),
                            .height = static_cast<unsigned>(h_px),
                            .uv = {0.F,
                                0.F,
                                static_cast<float>(receipt_dev_w / w_px),
                                static_cast<float>(receipt_dev_h / h_px)}};
                        const s::Target dst{.framebuffer = out_img.fbo,
                            .texture = out_img.texture,
                            .width = static_cast<unsigned>(cw),
                            .height = static_cast<unsigned>(ch),
                            .domain = {-float((MOVE_PAD + offset_x) / receipt_dev_w),
                                -float((MOVE_PAD + offset_y) / receipt_dev_h),
                                float(cw / receipt_dev_w),
                                float(ch / receipt_dev_h)},
                            .clear_before_render = true};
                        require(
                            instance.render_window(src, dst, s::WindowDrawMode::Owner, tick, error),
                            "Resize owner draw: " + error);
                        const auto pixels = out_img.pixels();
                        goldens.check(golden_name, cw, ch, pixels);

                        const auto uploads = instance.statistics().upload_bytes;
                        const auto calls = instance.wasm_statistics().host_calls;
                        require(instance.render_window(
                                    src, dst, s::WindowDrawMode::Replay, tick, error),
                            "Resize replay draw: " + error);
                        require(instance.statistics().upload_bytes == uploads &&
                                    instance.wasm_statistics().host_calls == calls &&
                                    out_img.pixels() == pixels,
                            "Resize replay mutated image or state");
                        captured = true;
                        break;
                    }
                }
                settle_worker_step(tick == 1);
            }
            require(captured, golden_name + ": missed deterministic Resize tick 6");
        };

        run_case("resize-default-1x", false, 1.0);
        run_case("resize-custom-15x", true, 1.5);
        std::printf("Resize goldens (1.0x default + 1.5x custom) passed\n");
    }

    void test_crumple_open_and_close_goldens(
        const char *crumple_manifest, w::WindowWorkerPool &pool, GoldenVerifier &goldens) {
        auto package = s::load_package(crumple_manifest);
        require(bool(package), package ? "" : package.error());
        require(package->supports(s::Event::Open) && package->supports(s::Event::Close) &&
                    package->window_lifecycle && package->window_lifecycle->worker_version == 3,
            "paper-crumple manifest contract mismatch");
        auto values =
            s::parameter_values(*package, R"({"duration_ms":600,"simulation_quality":1})");
        require(bool(values), values ? "" : values.error());

        s::Program program;
        std::string error;
        require(program.initialize_window(std::move(*package), *values, error, eglGetProcAddress),
            error);

        const TargetImage source_img(CRUMPLE_W, CRUMPLE_H, crumple_specimen());
        const TargetImage out_img(CRUMPLE_CW, CRUMPLE_CH);
        const s::Source source{
            .texture = source_img.texture, .width = CRUMPLE_W, .height = CRUMPLE_H};
        const s::Target target{.framebuffer = out_img.fbo,
            .texture = out_img.texture,
            .width = CRUMPLE_CW,
            .height = CRUMPLE_CH,
            .domain = {-float(CRUMPLE_PAD) / CRUMPLE_W,
                -float(CRUMPLE_PAD) / CRUMPLE_H,
                float(CRUMPLE_CW) / CRUMPLE_W,
                float(CRUMPLE_CH) / CRUMPLE_H},
            .clear_before_render = true};

        // Stay strictly below the host's v3 slice_limit ((1/120) * (0.6/1.4) = 0.0035714s) and
        // guest PUBLICATION_SLICE (1/240s) so each authorize_worker_window emits exactly 1 serial.
        constexpr double SLICE = 0.0035;

        // --- Open (Low quality, 600ms, strictly 1 in-flight job per visible serial) ---
        {
            s::Instance instance;
            require(instance.initialize(program, CRUMPLE_W, CRUMPLE_H, error), error);
            std::uint64_t first_visible = 0, last = 0;
            bool captured_crumpled = false, captured_unfolding = false, completed = false;

            // Open preparation runs in 24-job batches (serials 2..25, 26..49, 50..73, 74..97)
            // with advance_s = 0 (finalize_open runs on serial 74). Tick 1 seeds open_backlog
            // with 1 * SLICE so prep batches trigger; serial 98 consumes that 1 * SLICE and
            // any intermediate drain jobs have advance_s = 0. Once serial >= 98 stages and
            // prep batch 4 has fully drained, every subsequent staged serial advances by
            // strictly 1 * SLICE (1 job in flight), so unfold_steps == k always renders exact
            // k * SLICE independent of worker thread timing.
            constexpr std::uint64_t FIRST_UNFOLD_SERIAL = 98;
            std::uint64_t unfold_steps = 0;
            bool started_unfold = false;
            for (std::uint64_t tick = 1; tick < 5000; ++tick) {
                const double step_dt = started_unfold ? SLICE : (tick == 1 ? SLICE : 0.0);
                HyprimateWindowObservationV1 o{};
                o.tick = tick;
                o.acquisition_seed = 37;
                o.event_seed = 41;
                o.event = HyprimateOpen;
                o.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                o.phase = HyprimateWindowObserve;
                o.flags = HyprimateWindowOpenEnabled |
                          (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                o.delta_s = step_dt;
                o.sample_s = step_dt;
                o.event_elapsed_s = static_cast<double>(unfold_steps) * SLICE;
                o.requested_duration_s = .6;
                o.scale = 1.0;
                put_box(o.body, {100, 100, CRUMPLE_W, CRUMPLE_H});
                put_box(o.goal_body, {100, 100, CRUMPLE_W, CRUMPLE_H});
                put_box(o.capture, {0, 0, CRUMPLE_W, CRUMPLE_H});
                put_box(o.rest_capture, {0, 0, CRUMPLE_W, CRUMPLE_H});
                put_box(o.screen, {0, 0, 1280, 960});
                put_box(o.work_area, {0, 0, 1280, 960});

                HyprimateWindowStepResultV1 step{};
                require(instance.observe_window(o, *values, step, error) &&
                            step.status == HyprimateWindowDraw,
                    "Open observe: " + error);
                const s::Frame frame{.tick = tick,
                    .event = s::Event::Open,
                    .elapsed = float(o.event_elapsed_s),
                    .delta = float(SLICE),
                    .duration = .6F,
                    .width = CRUMPLE_W,
                    .height = CRUMPLE_H,
                    .scale = 1.0F};
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const auto status = instance.project_worker_window(o, frame, error);
                require(status != s::WindowProjectStatus::Error, "Open project: " + error);
                if (status == s::WindowProjectStatus::Complete) {
                    require(!instance.window_pose(s::WindowPoseSelection::Committed),
                        "Open completion retained pose");
                    completed = true;
                    break;
                }
                if (status == s::WindowProjectStatus::Staged) {
                    const auto serial = instance.window_worker_serial(true);
                    require(serial > last, "Open serial regressed");
                    if (!first_visible) first_visible = serial;
                    if (started_unfold) ++unfold_steps;
                    if (!started_unfold && serial >= FIRST_UNFOLD_SERIAL) started_unfold = true;
                    require(instance.authorize_worker_window(tick, pool, error),
                        "Open authorize: " + error);
                    require(instance.render_window(
                                source, target, s::WindowDrawMode::Owner, tick, error),
                        "Open owner draw: " + error);
                    require(instance.note_owner_draw(serial, 1, tick) &&
                                instance.confirm_presented(
                                    serial, 1, tick, s::PresentationProvenance::Exact),
                        "Open presentation confirmation");
                    if (unfold_steps == 21 && !captured_crumpled) {
                        goldens.check("open-crumpled", CRUMPLE_CW, CRUMPLE_CH, out_img.pixels());
                        captured_crumpled = true;
                    } else if (unfold_steps == 111 && !captured_unfolding) {
                        goldens.check("open-unfolding", CRUMPLE_CW, CRUMPLE_CH, out_img.pixels());
                        captured_unfolding = true;
                    }
                    if (!started_unfold) std::this_thread::sleep_for(std::chrono::milliseconds{15});
                    last = serial;
                } else if (!first_visible) {
                    require(instance.authorize_worker_window(tick, pool, error),
                        "Open prep authorize: " + error);
                    std::this_thread::sleep_for(std::chrono::milliseconds{4});
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds{1});
                }
            }
            require(captured_crumpled && captured_unfolding && completed,
                "Open missed crumpled/unfolding golden serials (first=" +
                    std::to_string(first_visible) + " last=" + std::to_string(last) +
                    " complete=" + std::to_string(completed) + ")");
        }

        // --- Close (Low quality, 600ms, strictly 1 in-flight job per serial) ---
        {
            PaperParams cp{};
            cp.duration = .6;
            cp.simulation_quality = PaperQuality::Low;
            PaperCrumple model;
            model.begin(Transition::Close, cp, 41, {CRUMPLE_W, CRUMPLE_H});
            PaperSurface surf;
            std::uint64_t fade_serial = 0;
            for (std::uint64_t step_idx = 1; step_idx < 400; ++step_idx) {
                model.frame(surf);
                if (!fade_serial && surf.opacity < .65F && surf.opacity > .25F) {
                    fade_serial = step_idx;
                    break;
                }
                if (!model.advance(SLICE)) break;
            }
            require(fade_serial > 40, "PaperCrumple Close did not reach expected fade serial");

            s::Instance instance;
            require(instance.initialize(program, CRUMPLE_W, CRUMPLE_H, error), error);
            std::uint64_t last = 0;
            bool captured_mid = false, captured_fade = false, completed = false;

            for (std::uint64_t tick = 1; tick < 5000; ++tick) {
                HyprimateWindowObservationV1 o{};
                o.tick = tick;
                o.acquisition_seed = 37;
                o.event_seed = 41;
                o.event = HyprimateClose;
                o.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                o.phase = HyprimateWindowObserve;
                o.flags = HyprimateWindowDying |
                          (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                o.delta_s = SLICE;
                o.sample_s = SLICE;
                o.event_elapsed_s = last ? static_cast<double>(last - 1) * SLICE : 0.0;
                o.requested_duration_s = .6;
                o.scale = 1.0;
                put_box(o.body, {100, 100, CRUMPLE_W, CRUMPLE_H});
                put_box(o.goal_body, {100, 100, CRUMPLE_W, CRUMPLE_H});
                put_box(o.capture, {0, 0, CRUMPLE_W, CRUMPLE_H});
                put_box(o.rest_capture, {0, 0, CRUMPLE_W, CRUMPLE_H});
                put_box(o.screen, {0, 0, 1280, 960});
                put_box(o.work_area, {0, 0, 1280, 960});

                HyprimateWindowStepResultV1 step{};
                require(instance.observe_window(o, *values, step, error) &&
                            step.status == HyprimateWindowDraw,
                    "Close observe: " + error);
                const s::Frame frame{.tick = tick,
                    .event = s::Event::Close,
                    .elapsed = float(o.event_elapsed_s),
                    .delta = float(SLICE),
                    .duration = .6F,
                    .width = CRUMPLE_W,
                    .height = CRUMPLE_H,
                    .scale = 1.0F};
                o.phase = HyprimateWindowProject;
                o.delta_s = 0;
                const auto status = instance.project_worker_window(o, frame, error);
                require(status != s::WindowProjectStatus::Error, "Close project: " + error);
                if (status == s::WindowProjectStatus::Complete) {
                    require(!instance.window_pose(s::WindowPoseSelection::Committed),
                        "Close completion retained pose");
                    glBindFramebuffer(GL_FRAMEBUFFER, out_img.fbo);
                    glClearColor(0, 0, 0, 0);
                    glClear(GL_COLOR_BUFFER_BIT);
                    const auto erased = out_img.pixels();
                    require(
                        std::ranges::all_of(erased, [](const Pixel &p) { return p == Pixel{}; }),
                        "Close target not erased");
                    require(!instance.render_window(
                                source, target, s::WindowDrawMode::Owner, tick, error),
                        "post-completion Close draw allowed");
                    completed = true;
                    break;
                }

                if (status == s::WindowProjectStatus::Staged) {
                    require(instance.authorize_worker_window(tick, pool, error),
                        "Close authorize: " + error);
                    const auto serial = instance.window_worker_serial(true);
                    require(serial > last, "Close serial regressed");
                    require(instance.render_window(
                                source, target, s::WindowDrawMode::Owner, tick, error),
                        "Close owner draw: " + error);
                    require(instance.note_owner_draw(serial, 1, tick) &&
                                instance.confirm_presented(
                                    serial, 1, tick, s::PresentationProvenance::Exact),
                        "Close presentation confirmation");
                    const auto pixels = out_img.pixels();
                    if (serial == 55 && !captured_mid) {
                        goldens.check("close-crumpling", CRUMPLE_CW, CRUMPLE_CH, pixels);
                        const auto uploads = instance.statistics().upload_bytes;
                        require(instance.render_window(
                                    source, target, s::WindowDrawMode::Replay, tick, error),
                            "Close Replay: " + error);
                        require(instance.statistics().upload_bytes == uploads &&
                                    out_img.pixels() == pixels,
                            "Close Replay mutated pixels or uploads");
                        captured_mid = true;
                    } else if (serial == fade_serial && !captured_fade) {
                        goldens.check("close-fade", CRUMPLE_CW, CRUMPLE_CH, pixels);
                        captured_fade = true;
                    }
                    last = serial;
                } else if (tick == 1) {
                    require(instance.authorize_worker_window(tick, pool, error),
                        "Close begin authorize: " + error);
                    std::this_thread::sleep_for(std::chrono::milliseconds{1});
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds{1});
                }
            }
            require(captured_mid && captured_fade && completed,
                "Close missed crumpling/fade golden serials (last=" + std::to_string(last) +
                    " fade=" + std::to_string(fade_serial) +
                    " complete=" + std::to_string(completed) + ")");
        }

        std::printf("Crumple Open + Close goldens passed\n");
    }
}  // namespace

int main(int argc, char *const *argv) try {
    if (argc < 4) {
        std::fprintf(stderr,
            "usage: %s <paper-worker/effect.json> <paper-resize/effect.json> "
            "<paper-crumple/effect.json> [--require-es30] [--generate-goldens] [--report-only]\n",
            argv[0]);
        return 2;
    }
    const char *worker_manifest = argv[1];
    const char *resize_manifest = argv[2];
    const char *crumple_manifest = argv[3];
    bool require_es30 = false;
    bool generate_goldens = false;
    bool report_only = false;
    for (int i = 4; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--require-es30")
            require_es30 = true;
        else if (arg == "--generate-goldens")
            generate_goldens = true;
        else if (arg == "--report-only")
            report_only = true;
        else {
            std::fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    const gl_harness::CContext context;
    if (!context.valid()) return 77;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    std::printf("GL_VERSION=%s GL_RENDERER=%s\n",
        reinterpret_cast<const char *>(glGetString(GL_VERSION)),
        reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
    if (require_es30 && (major != 3 || minor != 0)) return 77;

    glDisable(GL_DITHER);
    GoldenVerifier goldens{.dir = PAPER_GOLDEN_DIR,
        .generate = generate_goldens,
        .es30 = require_es30,
        .report_only = report_only};

    const auto pool = s::make_window_worker_pool();
    require(bool(pool), "Paper worker pool unavailable");

    test_move_and_fold_witness(worker_manifest, *pool, goldens);
    test_resize_goldens(resize_manifest, *pool, goldens);
    test_crumple_open_and_close_goldens(crumple_manifest, *pool, goldens);

    std::printf("Paper package golden and behavioral tests passed\n");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "PaperPackageTests: %s\n", error.what());
    return 1;
}

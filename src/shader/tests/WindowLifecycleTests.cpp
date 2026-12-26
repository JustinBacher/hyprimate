// Raw GLES transaction proof for the opt-in window-lifecycle WASM profile.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <EGL/egl.h>
// clang-format off
// <GLES2/gl2ext.h> uses types declared by <GLES3/gl3.h>, so it must follow
// <GLES3/gl3.h>; clang-format would otherwise sort it before <GLES3/gl3.h>.
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
// clang-format on

#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "shader/WindowReceiptViewport.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#include <cstdlib>

#include <unistd.h>
#endif

#include "Check.hpp"
#include "GlHarness.hpp"
#include "hyprimate_window_v1.h"
#include "shared/ScopeExit.hpp"
namespace {
    // Gate only the pools used by scheduling witnesses so queue saturation
    // never depends on guest speed.
    std::atomic<int> worker_lane_gate{};
    std::atomic<std::uint64_t> worker_invocations{};

    void worker_before_invocation(void *) noexcept {
        worker_invocations.fetch_add(1, std::memory_order_relaxed);
    }

    void worker_after_status_load(void *) noexcept {
        int armed = 1;
        if (!worker_lane_gate.compare_exchange_strong(armed, 2, std::memory_order_acq_rel)) return;
        worker_lane_gate.wait(2, std::memory_order_acquire);
    }

    constexpr hyprimate::wasm::WindowWorkerPool::TestHooks WORKER_TEST_HOOKS{
        .after_status_load = worker_after_status_load,
        .before_invocation = worker_before_invocation,
    };
}  // namespace

namespace upload_probe {
    unsigned calls = 0;
    unsigned armed_calls = 0;
    std::uint64_t bytes = 0;
    bool fail_second = false;
}  // namespace upload_probe

extern "C" void GL_APIENTRY __real_glBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, const void *data);
extern "C" void GL_APIENTRY __wrap_glBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    ++upload_probe::calls;
    if (upload_probe::fail_second && ++upload_probe::armed_calls == 2) {
        upload_probe::fail_second = false;
        // Let the real driver set GL_INVALID_VALUE without changing the second buffer.
        __real_glBufferSubData(target, offset, GLsizeiptr{-1}, data);
        return;
    }
    if (size > 0) upload_probe::bytes += static_cast<std::uint64_t>(size);
    __real_glBufferSubData(target, offset, size, data);
}
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
namespace finish_probe {
    bool active = false;
    unsigned calls = 0;
}  // namespace finish_probe
extern "C" void GL_APIENTRY __real_glFinish();
extern "C" void GL_APIENTRY __wrap_glFinish() {
    if (finish_probe::active) ++finish_probe::calls;
    __real_glFinish();
}
#else
extern "C" void GL_APIENTRY __real_glFinish();
extern "C" void GL_APIENTRY __wrap_glFinish() {
    __real_glFinish();
}
#endif

namespace draw_probe {
    bool fail_next = false;
    bool fail_next_elements = false;
    unsigned indexed_calls = 0;
    GLint fail_on_framebuffer = 0;
    bool capture_framebuffer = false;
    GLint framebuffer = 0;
}  // namespace draw_probe

extern "C" void GL_APIENTRY __real_glDrawArrays(GLenum mode, GLint first, GLsizei count);
extern "C" void GL_APIENTRY __wrap_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (std::exchange(draw_probe::capture_framebuffer, false))
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_probe::framebuffer);
    bool fail = std::exchange(draw_probe::fail_next, false);
    if (draw_probe::fail_on_framebuffer) {
        GLint current = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &current);
        if (current == draw_probe::fail_on_framebuffer) {
            draw_probe::fail_on_framebuffer = 0;
            fail = true;
        }
    }
    if (fail) {
        // Ask the real driver to reject the selected private raster submission.
        __real_glDrawArrays(mode, first, -1);
        return;
    }
    __real_glDrawArrays(mode, first, count);
}
extern "C" void GL_APIENTRY __real_glDrawElements(
    GLenum mode, GLsizei count, GLenum type, const void *indices);
extern "C" void GL_APIENTRY __wrap_glDrawElements(
    GLenum mode, GLsizei count, GLenum type, const void *indices) {
    ++draw_probe::indexed_calls;
    if (std::exchange(draw_probe::fail_next_elements, false)) {
        // Reject the first indexed raster submission through the real GLES driver.
        __real_glDrawElements(mode, -1, type, indices);
        return;
    }
    __real_glDrawElements(mode, count, type, indices);
}

namespace texture_probe {
    bool fail_next = false;
    GLint rejected_name = 0;
    bool record = false;
    GLuint first_name = 0;
    unsigned calls = 0;
}  // namespace texture_probe

extern "C" void GL_APIENTRY __real_glTexStorage2D(
    GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height);
extern "C" void GL_APIENTRY __wrap_glTexStorage2D(
    GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height) {
    ++texture_probe::calls;
    if (texture_probe::record && !texture_probe::first_name) {
        GLint name = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
        texture_probe::first_name = static_cast<GLuint>(name);
    }
    if (std::exchange(texture_probe::fail_next, false)) {
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_probe::rejected_name);
        __real_glTexStorage2D(target, levels, format, -1, height);
        return;
    }
    __real_glTexStorage2D(target, levels, format, width, height);
}

namespace renderbuffer_probe {
    bool fail_next = false;
    unsigned calls = 0;
    bool fail_restore = false, restore_pending = false;
}  // namespace renderbuffer_probe
extern "C" void GL_APIENTRY __real_glRenderbufferStorage(
    GLenum target, GLenum format, GLsizei width, GLsizei height);
extern "C" void GL_APIENTRY __wrap_glRenderbufferStorage(
    GLenum target, GLenum format, GLsizei width, GLsizei height) {
    ++renderbuffer_probe::calls;
    if (std::exchange(renderbuffer_probe::fail_restore, false))
        renderbuffer_probe::restore_pending = true;
    if (std::exchange(renderbuffer_probe::fail_next, false)) {
        __real_glRenderbufferStorage(target, format, -1, height);
        return;
    }
    __real_glRenderbufferStorage(target, format, width, height);
}

namespace framebuffer_probe {
    unsigned fail_on_call = 0;
}
extern "C" GLenum GL_APIENTRY __real_glCheckFramebufferStatus(GLenum target);
extern "C" GLenum GL_APIENTRY __wrap_glCheckFramebufferStatus(GLenum target) {
    if (framebuffer_probe::fail_on_call && --framebuffer_probe::fail_on_call == 0)
        return GL_FRAMEBUFFER_UNSUPPORTED;
    return __real_glCheckFramebufferStatus(target);
}
extern "C" void GL_APIENTRY __real_glBindRenderbuffer(GLenum target, GLuint name);
extern "C" void GL_APIENTRY __wrap_glBindRenderbuffer(GLenum target, GLuint name) {
    __real_glBindRenderbuffer(target, name);
    if (std::exchange(renderbuffer_probe::restore_pending, false))
        __real_glBindRenderbuffer(GL_TEXTURE_2D, name);
}
namespace compute_probe {
    using Dispatch = void(GL_APIENTRYP)(GLuint, GLuint, GLuint);
    bool fail_next_dispatch = false;
    unsigned dispatches = 0;

    void GL_APIENTRY dispatch_compute(GLuint x, GLuint y, GLuint z) {
        static const auto REAL = reinterpret_cast<Dispatch>(eglGetProcAddress("glDispatchCompute"));
        ++dispatches;
        if (std::exchange(fail_next_dispatch, false))
            REAL(std::numeric_limits<GLuint>::max(), y, z);
        else
            REAL(x, y, z);
    }

    hyprimate::compute::GlResolver::Proc resolve(const char *name, void *) noexcept {
        if (std::string_view{name} == "glDispatchCompute")
            return reinterpret_cast<hyprimate::compute::GlResolver::Proc>(&dispatch_compute);
        return reinterpret_cast<hyprimate::compute::GlResolver::Proc>(eglGetProcAddress(name));
    }

    bool current(void *owner) noexcept {
        return owner && eglGetCurrentContext() == *static_cast<EGLContext *>(owner);
    }
}  // namespace compute_probe

namespace {
    using namespace hyprimate::shader;
    using Pixel = std::array<std::uint8_t, 4>;
    constexpr Pixel OLD_PIXEL{31, 63, 95, 255};
    constexpr std::uint64_t ACQUISITION_SEED = 0x123456789abcdef0ULL;
    constexpr std::uint64_t EVENT_SEED = 0x0fedcba987654321ULL;
    constexpr std::uint64_t INDEXED_U16_SEED = 0x6a09e667f3bcc909ULL;
    constexpr std::uint64_t INDEXED_U32_SEED = 0xbb67ae8584caa73bULL;

    bool pixel_is(Pixel actual, Pixel expected, const char *what) {
        for (std::size_t i = 0; i < actual.size(); ++i) {
            if (std::abs(static_cast<int>(actual[i]) - static_cast<int>(expected[i])) > 3) {
                std::fprintf(stderr,
                    "%s pixel was (%u,%u,%u,%u), expected (%u,%u,%u,%u)\n",
                    what,
                    unsigned(actual[0]),
                    unsigned(actual[1]),
                    unsigned(actual[2]),
                    unsigned(actual[3]),
                    unsigned(expected[0]),
                    unsigned(expected[1]),
                    unsigned(expected[2]),
                    unsigned(expected[3]));
                return false;
            }
        }
        return true;
    }

    struct TargetImage {
        Target target{};
        bool valid = false;

        TargetImage(unsigned width, unsigned height, GLenum format = GL_RGBA8) {
            glGenTextures(1, &target.texture);
            glBindTexture(GL_TEXTURE_2D, target.texture);
            glTexStorage2D(GL_TEXTURE_2D,
                1,
                format,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &target.framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
            target.width = width;
            target.height = height;
            target.clear_before_render = true;
            valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        ~TargetImage() {
            glDeleteFramebuffers(1, &target.framebuffer);
            glDeleteTextures(1, &target.texture);
        }
        void fill(Pixel value) const {
            GLint previous = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            glClearColor(value[0] / 255.F, value[1] / 255.F, value[2] / 255.F, value[3] / 255.F);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
        }
        Pixel pixel(int x, int y) const {
            GLint previous = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
            Pixel result{};
            glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, result.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous));
            return result;
        }
    };

    struct SourceImage {
        Source source{};
        SourceImage() {
            glGenTextures(1, &source.texture);
            glBindTexture(GL_TEXTURE_2D, source.texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
            constexpr Pixel white{255, 255, 255, 255};
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            source.width = source.height = 1;
        }
        void set(Pixel value) const {
            glBindTexture(GL_TEXTURE_2D, source.texture);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, value.data());
        }
        ~SourceImage() {
            glDeleteTextures(1, &source.texture);
        }
    };

    Value scalar(float number) {
        Value value;
        value.type = ValueType::Float;
        value.numbers[0] = number;
        return value;
    }
    Value tint(float red, float green, float blue) {
        Value value;
        value.type = ValueType::Vec4;
        value.numbers = {red, green, blue, 1.F};
        return value;
    }
    Values bank(float red, float green, float blue) {
        return {tint(red, green, blue), scalar(1.F)};
    }

    Package make_package(std::string wasm) {
        Package package;
        package.version = 2;
        package.wasm = std::move(wasm);
        package.events = {Event::Open, Event::Move, Event::Close};
        package.window_lifecycle.emplace();
        Parameter tint_parameter;
        tint_parameter.name = "tint";
        tint_parameter.initial = tint(1.F, 0.F, 0.F);
        tint_parameter.minimum = 0.0;
        tint_parameter.maximum = 1.0;
        Parameter phase_parameter;
        phase_parameter.name = "phase";
        phase_parameter.initial = scalar(1.F);
        phase_parameter.minimum = 0.0;
        phase_parameter.maximum = 1.0;
        package.parameters = {tint_parameter, phase_parameter};
        package.buffers = {
            Buffer{.name = "positions", .bytes = 12 * sizeof(float), .initial = {}},
            Buffer{.name = "colors", .bytes = 24 * sizeof(float), .initial = {}},
        };
        Mesh mesh;
        mesh.name = "quad";
        mesh.count = 6;
        mesh.attributes = {
            Attribute{.location = 0,
                .components = 2,
                .stride = 2 * sizeof(float),
                .offset = 0,
                .divisor = 0,
                .buffer = {ResourceKind::Buffer, 0, Side::Single}},
            Attribute{.location = 1,
                .components = 4,
                .stride = 4 * sizeof(float),
                .offset = 0,
                .divisor = 0,
                .buffer = {ResourceKind::Buffer, 1, Side::Single}},
        };
        package.meshes.push_back(std::move(mesh));

        Pass initialize;
        initialize.name = "begin";
        initialize.phase = Phase::Initialize;
        initialize.cpu = "begin";
        initialize.clear = false;
        Pass observe;
        observe.name = "observe";
        observe.phase = Phase::Update;
        observe.cpu = "observe";
        observe.clear = false;
        Pass project;
        project.name = "project";
        project.phase = Phase::Update;
        project.cpu = "project";
        project.clear = false;
        project.cpu_parameters = {1};
        project.outputs = {
            Ref{ResourceKind::Buffer, 0, Side::Single},
            Ref{ResourceKind::Buffer, 1, Side::Single},
        };
        Pass render;
        render.name = "render";
        render.vertex = R"(
            layout(location = 0) in highp vec2 position;
            layout(location = 1) in highp vec4 vertex_color;
            out highp vec2 hypr_uv;
            out highp vec4 vertex_tint;
            void main() {
                gl_Position = vec4(position, 0.0, 1.0);
                hypr_uv = position * 0.5 + 0.5;
                vertex_tint = vertex_color;
            }
        )";
        render.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() { color = vertex_tint * tint * phase; }
        )";
        render.mesh = 0;
        render.outputs = {Ref{ResourceKind::Output, 0, Side::Single}};
        render.clear = true;
        package.passes = {initialize, observe, project, render};
        return package;
    }

    HyprimateWindowObservationV1 observation(std::uint64_t tick,
        Event event,
        std::uint64_t acquisition_seed = ACQUISITION_SEED,
        std::uint64_t event_seed = EVENT_SEED,
        unsigned width = 32,
        unsigned height = 32) {
        HyprimateWindowObservationV1 value{};
        value.tick = tick;
        value.acquisition_seed = acquisition_seed;
        value.event_seed = event_seed;
        value.event = event == Event::Open     ? HyprimateOpen
                      : event == Event::Close  ? HyprimateClose
                      : event == Event::Resize ? HyprimateResize
                                               : HyprimateMove;
        value.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                         : static_cast<std::uint32_t>(tick == 2   ? HyprimateOpen
                                                                      : tick == 6 ? HyprimateClose
                                                                                  : HyprimateMove);
        value.phase = HyprimateWindowObserve;
        value.flags = HyprimateWindowPointerValid | (tick <= 2 ? HyprimateWindowEventEntry : 0);
        value.delta_s = 1.0 / 60.0;
        value.event_elapsed_s = static_cast<double>(tick) / 60.0;
        value.sample_s = value.event_elapsed_s;
        value.requested_duration_s = 0.25;
        value.scale = 1.0;
        const double box[4]{0.0, 0.0, static_cast<double>(width), static_cast<double>(height)};
        const auto setBox = [&](double *to) {
            for (unsigned i = 0; i < 4; ++i) to[i] = box[i];
        };
        setBox(value.body);
        setBox(value.capture);
        setBox(value.goal_body);
        setBox(value.rest_capture);
        setBox(value.screen);
        setBox(value.work_area);
        if (tick > 1) {
            value.motion_flags = HyprimateWindowMotionSample;
            setBox(value.motion_from_body);
            setBox(value.motion_from_capture);
            setBox(value.motion_body);
            setBox(value.motion_capture);
        }
        value.pointer[0] = value.pointer[1] = 0.5;
        return value;
    }
    Package make_worker_package(std::string wasm) {
        auto package = make_package(std::move(wasm));
        package.events = {Event::Move};
        package.window_lifecycle->worker_version = 1;
        auto project = std::move(package.passes[2]);
        auto render = std::move(package.passes.back());
        project.cpu = "worker";
        project.cpu_parameters.clear();
        project.outputs = {
            Ref{ResourceKind::Buffer, 0, Side::Single},
            Ref{ResourceKind::Buffer, 1, Side::Single},
        };
        package.passes = {std::move(project), std::move(render)};
        return package;
    }
    Package make_indexed_worker_package(std::string wasm) {
        auto package = make_worker_package(std::move(wasm));
        package.parameters[0].initial = tint(1.F, 1.F, 1.F);
        package.meshes[0].index_stream = IndexStream{IndexFormat::U16, 6};
        package.passes.back().blend = BlendMode::None;
        package.passes[0].outputs.push_back(Ref{ResourceKind::MeshIndices, 0, Side::Single});
        return package;
    }

    Package make_u32_worker_package(std::string wasm) {
        auto package = make_worker_package(std::move(wasm));
        package.buffers.clear();
        package.parameters[0].initial = tint(1.F, 1.F, 1.F);
        auto &mesh = package.meshes[0];
        mesh.count = 65539;
        mesh.attributes.clear();
        mesh.index_stream = IndexStream{IndexFormat::U32, 3};
        package.passes[0].outputs = {
            Ref{ResourceKind::MeshIndices, 0, Side::Single},
        };
        package.passes.back().vertex = R"(
            out highp vec2 hypr_uv;
            void main() {
                vec2 position;
                if (gl_VertexID == 65536) position = vec2(-0.75, -0.75);
                else if (gl_VertexID == 65537) position = vec2(0.75, -0.75);
                else position = vec2(0.0, 0.75);
                gl_Position = vec4(position, 0.0, 1.0);
                hypr_uv = position * 0.5 + 0.5;
            }
        )";
        package.passes.back().fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { color = tint * phase; }
        )";
        return package;
    }

    HyprimateWindowObservationV1 worker_observation(
        std::uint64_t tick, std::uint64_t acquisition_seed = ACQUISITION_SEED) {
        auto value = observation(tick, Event::Move, acquisition_seed);
        value.flags |= HyprimateWindowMovementEnabled;
        value.delta_s = 1.0 / 60.0;
        value.sample_s = 1.0 / 60.0;
        return value;
    }

    Frame worker_frame(const HyprimateWindowObservationV1 &input) {
        Frame frame{};
        frame.tick = input.tick;
        frame.seed = input.acquisition_seed;
        frame.event = Event::Move;
        frame.elapsed = static_cast<float>(input.event_elapsed_s);
        frame.delta = static_cast<float>(input.delta_s);
        frame.duration = static_cast<float>(input.requested_duration_s);
        frame.width = static_cast<float>(input.capture[2]);
        frame.height = static_cast<float>(input.capture[3]);
        frame.scale = static_cast<float>(input.scale);
        frame.geometry = {static_cast<float>(input.body[0]),
            static_cast<float>(input.body[1]),
            static_cast<float>(input.body[2]),
            static_cast<float>(input.body[3])};
        frame.previous_geometry = frame.geometry;
        frame.pointer_x = static_cast<float>(input.pointer[0]);
        frame.pointer_y = static_cast<float>(input.pointer[1]);
        frame.pointer_valid = (input.flags & HyprimateWindowPointerValid) != 0;
        return frame;
    }

    WindowProjectStatus project_worker(Instance &instance,
        HyprimateWindowObservationV1 input,
        const Values &values,
        std::string &error) {
        HyprimateWindowStepResultV1 result{};
        const bool observed = instance.observe_window(input, values, result, error);
        if (!observed)
            std::fprintf(stderr,
                "worker observe tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        CHECK(observed);
        if (!observed) return WindowProjectStatus::Error;
        CHECK(result.status == HyprimateWindowDraw);
        const auto frame = worker_frame(input);
        input.phase = HyprimateWindowProject;
        input.delta_s = 0.0;
        const auto status = instance.project_worker_window(input, frame, error);
        if (status == WindowProjectStatus::Error)
            std::fprintf(stderr,
                "worker project tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        return status;
    }
    bool wait_for_worker_frame(Instance &instance,
        const Values &values,
        std::string &error,
        std::uint64_t seed,
        std::uint64_t &tick,
        std::uint64_t expected_frame_tick) {
        // Advance real observations until the worker cutoff exposes this exact
        // receipt frame; readiness is observed from the staged frame, not inferred
        // from a sleep duration or the compositor tick that selected it.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{200};
        std::this_thread::sleep_for(std::chrono::milliseconds{16});
        do {
            ++tick;
            const auto status =
                project_worker(instance, worker_observation(tick, seed), values, error);
            if (status == WindowProjectStatus::Error || status == WindowProjectStatus::Complete) {
                CHECK(false);
                return false;
            }
            if (status == WindowProjectStatus::Staged) {
                const auto staged = instance.window_pose(WindowPoseSelection::Staged);
                CHECK(staged && staged->tick == tick);
                if (staged && staged->frame.tick == expected_frame_tick) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{16});
        } while (std::chrono::steady_clock::now() < deadline);
        std::fprintf(stderr,
            "worker did not expose receipt frame %llu\n",
            static_cast<unsigned long long>(expected_frame_tick));
        CHECK(false);
        return false;
    }

    bool observe_project(Instance &instance,
        HyprimateWindowObservationV1 input,
        const Values &values,
        std::string &error) {
        HyprimateWindowStepResultV1 result{};
        const bool observed = instance.observe_window(input, values, result, error);
        if (!observed)
            std::fprintf(stderr,
                "observe tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        CHECK(observed);
        if (!observed) return false;
        CHECK(result.status == HyprimateWindowDraw);
        CHECK(result.action == HyprimateWindowActionNone);
        input.phase = HyprimateWindowProject;
        input.delta_s = 0.0;
        Frame frame{};
        frame.tick = input.tick;
        frame.seed = input.acquisition_seed;
        frame.event = input.event == HyprimateOpen     ? Event::Open
                      : input.event == HyprimateClose  ? Event::Close
                      : input.event == HyprimateResize ? Event::Resize
                                                       : Event::Move;
        frame.elapsed = static_cast<float>(input.event_elapsed_s);
        frame.duration = static_cast<float>(input.requested_duration_s);
        frame.width = static_cast<float>(input.capture[2]);
        frame.height = static_cast<float>(input.capture[3]);
        frame.scale = static_cast<float>(input.scale);
        frame.geometry = {static_cast<float>(input.body[0]),
            static_cast<float>(input.body[1]),
            static_cast<float>(input.body[2]),
            static_cast<float>(input.body[3])};
        frame.previous_geometry = frame.geometry;
        frame.pointer_x = static_cast<float>(input.pointer[0]);
        frame.pointer_y = static_cast<float>(input.pointer[1]);
        frame.pointer_valid = (input.flags & HyprimateWindowPointerValid) != 0;
        const bool projected = instance.project_window(input, frame, error);
        if (!projected)
            std::fprintf(stderr,
                "project tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        CHECK(projected);
        return projected;
    }
    bool observe_only(Instance &instance,
        HyprimateWindowObservationV1 input,
        const Values &values,
        std::string &error) {
        HyprimateWindowStepResultV1 result{};
        const bool observed = instance.observe_window(input, values, result, error);
        if (!observed)
            std::fprintf(stderr,
                "observe tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        CHECK(observed);
        return observed;
    }

    bool render(Instance &instance,
        const SourceImage &source,
        const TargetImage &target,
        WindowDrawMode mode,
        std::uint64_t tick,
        std::string &error) {
        const bool result = instance.render_window(source.source, target.target, mode, tick, error);
        if (!result)
            std::fprintf(stderr,
                "render tick %llu (%s): %s\n",
                static_cast<unsigned long long>(tick),
                mode == WindowDrawMode::Owner ? "owner" : "replay",
                error.c_str());
        return result;
    }
    bool start_indexed_worker(Instance &instance,
        Program &program,
        const Values &values,
        hyprimate::wasm::WindowWorkerPool &pool,
        const SourceImage &source,
        const TargetImage &target,
        std::uint64_t seed,
        std::uint64_t &tick,
        std::string &error) {
        CHECK(instance.initialize(program, 32, 32, error));
        if (g_failures) return false;
        tick = 1;
        CHECK(project_worker(instance, worker_observation(tick, seed), values, error) ==
              WindowProjectStatus::Awaiting);
        CHECK(instance.authorize_worker_window(tick, pool, error));
        if (!wait_for_worker_frame(instance, values, error, seed, tick, 1)) return false;
        CHECK(instance.authorize_worker_window(tick, pool, error));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
        const auto committed = instance.window_pose(WindowPoseSelection::Committed);
        CHECK(committed && committed->tick == tick && committed->frame.tick == 1);
        return committed != nullptr;
    }

    void static_indexed_prefix(const std::string &wasm) {
        auto package = make_package(wasm);
        Parameter count;
        count.name = "draw_count";
        count.initial.type = ValueType::Int;
        count.initial.integer = 9;
        count.minimum = 0;
        count.maximum = 9;
        package.parameters.push_back(count);
        auto &mesh = package.meshes[0];
        // Index 5 is not the last element of the six-index prefix.
        mesh.indices = {0, 1, 2, 5, 0, 1, 2, 0, 1};
        mesh.draw_count_parameter = 2;
        package.passes[2].cpu = "indexed_prefix_project";
        package.passes[2].cpu_parameters = {2};
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program program;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "prepare static indexed prefix: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        const SourceImage source;
        const TargetImage target(32, 32);
        CHECK(target.valid);
        if (!target.valid) return;

        // Populate the entire GPU buffer first, so a later under-covered draw
        // would otherwise be able to fetch stale vertex 5.
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(pixel_is(target.pixel(16, 16), {0, 0, 0, 0}, "zero static index prefix"));
        CHECK(observe_project(instance, observation(3, Event::Move), *values, error));
        const auto beforeUploads = upload_probe::calls;
        const auto beforeBytes = upload_probe::bytes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 3, error));
        CHECK(upload_probe::calls == beforeUploads + 2);
        CHECK(upload_probe::bytes == beforeBytes + 3 * 6 * sizeof(float));
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "static triangle prefix uses only staged vertices"));

        auto input = observation(4, Event::Move);
        CHECK(observe_only(instance, input, *values, error));
        const auto frame = worker_frame(input);
        input.phase = HyprimateWindowProject;
        input.delta_s = 0;
        const auto rejectedUploads = upload_probe::calls;
        const auto rejectedDraws = draw_probe::indexed_calls;
        CHECK(!instance.project_window(input, frame, error));
        CHECK(error == "staged output does not match active mesh and block coverage");
        CHECK(upload_probe::calls == rejectedUploads);
        CHECK(draw_probe::indexed_calls == rejectedDraws);
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "under-covered static prefix cannot read stale vertices"));

        // A partial static triangle prefix cannot split a primitive.
        Instance split;
        CHECK(split.initialize(program, 32, 32, error));
        auto split_input = observation(1, Event::Open, 0x243f6a8885a308d3ULL);
        CHECK(observe_only(split, split_input, *values, error));
        auto split_frame = worker_frame(split_input);
        split_frame.event = Event::Open;
        split_input.phase = HyprimateWindowProject;
        split_input.delta_s = 0;
        CHECK(!split.project_window(split_input, split_frame, error));
        CHECK(error == "invalid window mesh draw count");
    }

    void lifecycle_block_destination_over(const std::string &wasm) {
        auto package = make_package(wasm);
        package.passes[2].cpu = "project_material";
        package.buffers[1].bytes = 4 * sizeof(float);
        package.meshes[0].attributes.resize(1);
        auto &first = package.passes.back();
        first.vertex = R"(
            in highp vec2 position;
            out highp vec2 hypr_uv;
            void main() {
                gl_Position = vec4(position, 0.0, 1.0);
                hypr_uv = position * 0.5 + 0.5;
            }
        )";
        first.fragment = R"(
            layout(std140) uniform Material { highp vec4 data; };
            layout(location = 0) out highp vec4 color;
            void main() { color = data * vec4(0.5, 0.0, 0.0, 0.5); }
        )";
        first.blocks = {{"Material", Ref{ResourceKind::Buffer, 1, Side::Single}}};
        first.blend = BlendMode::Premultiplied;

        Pass finish = first;
        finish.name = "destination_over";
        finish.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { color = vec4(0.0, 0.5, 0.0, 0.5); }
        )";
        finish.blocks.clear();
        finish.blend = BlendMode::DestinationOver;
        finish.clear = false;
        package.passes.push_back(std::move(finish));

        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        {
            auto packed = package;
            packed.passes[3].fragment = R"(
                layout(packed) uniform Material { highp vec4 skipped[16]; highp vec4 data; };
                layout(location = 0) out highp vec4 color;
                void main() { color = data; }
            )";
            Program rejected;
            CHECK(
                !rejected.initialize_window(std::move(packed), *values, error, eglGetProcAddress));
            CHECK(error.find("layout(std140)") != std::string::npos);
        }
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "prepare lifecycle block package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        const SourceImage source;
        const TargetImage target(32, 32);
        const TargetImage rgb(32, 32, GL_RGB8);
        CHECK(target.valid && rgb.valid);
        if (!target.valid || !rgb.valid) return;

        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        const unsigned beforeInvalidTarget = upload_probe::calls;
        rgb.fill(OLD_PIXEL);
        CHECK(!render(instance, source, rgb, WindowDrawMode::Owner, 1, error));
        CHECK(upload_probe::calls == beforeInvalidTarget);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) &&
              instance.window_pose(WindowPoseSelection::Staged)->tick == 1);
        CHECK(pixel_is(rgb.pixel(16, 16), OLD_PIXEL, "RGB target rejected before owner commit"));

        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(instance.window_pose(WindowPoseSelection::Committed) &&
              instance.window_pose(WindowPoseSelection::Committed)->tick == 1);
        CHECK(pixel_is(target.pixel(8, 16),
            {128, 64, 0, 191},
            "std140 material and destination-over produce distinct premultiplied result"));
        CHECK(pixel_is(
            target.pixel(24, 16), {0, 0, 0, 0}, "destination-over stays inside the private mesh"));

        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            target.pixel(20, 16), {0, 0, 0, 0}, "replay ignores alternate staged mesh packet"));
        CHECK(pixel_is(
            target.pixel(12, 16), {128, 64, 0, 191}, "replay uses committed std140 material"));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(instance.window_pose(WindowPoseSelection::Committed) &&
              instance.window_pose(WindowPoseSelection::Committed)->tick == 2);
        CHECK(pixel_is(target.pixel(12, 16),
            {64, 64, 0, 191},
            "valid alternate Project packet becomes owner render"));
    }

    void lifecycle_private_intermediates(const std::string &wasm) {
        auto package = make_package(wasm);
        Texture scene;
        scene.name = "paper_scene";
        scene.lifetime = Lifetime::Transient;
        Texture mask;
        mask.name = "swarm_mask";
        mask.lifetime = Lifetime::Transient;
        package.textures = {scene, mask};

        Pass depth;
        depth.name = "paper_depth";
        depth.phase = Phase::Render;
        depth.vertex = package.passes.back().vertex;
        depth.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                gl_FragDepth = 0.25;
                color = vertex_tint * tint * phase;
            }
        )";
        depth.mesh = 0;
        depth.outputs = {{ResourceKind::Texture, 0, Side::Single}};
        depth.depth_test = DepthTest::LessEqual;
        depth.depth_attachment = DepthAttachmentOptions{"paper_private_depth", true, true};
        depth.clear = true;

        Pass depth_load = depth;
        depth_load.name = "paper_depth_load";
        depth_load.depth_attachment = DepthAttachmentOptions{"paper_private_depth", false, false};
        depth_load.clear = false;
        depth_load.depth_test = DepthTest::Less;
        depth_load.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                gl_FragDepth = 0.75;
                color = vec4(0.0, 1.0, 1.0, 1.0);
            }
        )";

        Pass mask_pass;
        mask_pass.name = "swarm_mask";
        mask_pass.phase = Phase::Render;
        mask_pass.vertex = default_vertex();
        mask_pass.fragment = R"(
            uniform highp sampler2D paper;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(paper, hypr_uv); }
        )";
        mask_pass.inputs = {{"paper", {ResourceKind::Texture, 0, Side::Single}}};
        mask_pass.outputs = {{ResourceKind::Texture, 1, Side::Single}};
        mask_pass.clear = true;

        auto &present = package.passes.back();
        present.vertex = default_vertex();
        present.mesh = -1;
        present.fragment = R"(
            uniform highp sampler2D mask;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(mask, hypr_uv); }
        )";
        present.inputs = {{"mask", {ResourceKind::Texture, 1, Side::Single}}};
        package.passes.insert(package.passes.end() - 1, {depth, depth_load, mask_pass});
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        Instance instance;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        CHECK(prepared);
        if (!prepared) return;
        CHECK(instance.initialize(program, 32, 32, error));
        const SourceImage source;
        const TargetImage target(32, 32);
        CHECK(target.valid);
        if (!target.valid) return;

        const auto red = bank(1.F, 0.F, 0.F);
        const auto green = bank(0.F, 1.F, 0.F);
        CHECK(observe_project(instance, observation(1, Event::Open), red, error));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(target.pixel(8, 16),
            {128, 0, 0, 128},
            "owner commits private depth and mask passes with staged Project geometry and tint"));

        CHECK(observe_project(instance, observation(2, Event::Move), green, error));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 191, 0, 191},
            "shifted owner recomputes private passes with staged Project geometry and tint"));
        CHECK(pixel_is(target.pixel(8, 16),
            {0, 0, 0, 0},
            "fullscreen consumer sees reused scratch cleared beyond shifted geometry"));

        CHECK(observe_project(instance, observation(3, Event::Move), bank(0.F, 0.F, 1.F), error));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 2, error));
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 191, 0, 191},
            "stale-stage replay recomputes scratch from committed geometry and uniforms"));
        CHECK(pixel_is(target.pixel(24, 16),
            {0, 0, 0, 0},
            "replay first-clears reused scratch and ignores shifted pending coverage"));

        Instance failing;
        CHECK(failing.initialize(program, 32, 32, error));
        CHECK(observe_project(failing, observation(1, Event::Open), red, error));
        target.fill(OLD_PIXEL);
        draw_probe::fail_next = true;
        CHECK(!render(failing, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(!std::exchange(draw_probe::fail_next, false));
        CHECK(failing.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(pixel_is(target.pixel(8, 16),
            OLD_PIXEL,
            "failed earlier private intermediate leaves borrowed output untouched"));
    }

    void lifecycle_output_depth(const std::string &wasm, const SourceImage &source) {
        {
            auto package = make_package(wasm);
            const auto values = parameter_values(package);
            Program program;
            Instance instance;
            const TargetImage target(32, 32);
            std::string error;
            CHECK(values && target.valid &&
                  program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
            if (values && target.valid && instance.initialize(program, 32, 32, error)) {
                const auto allocations = instance.statistics().allocations;
                CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
                CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
                CHECK(instance.statistics().allocations == allocations);
            } else
                CHECK(false);
        }
        for (const auto test : {DepthTest::Less, DepthTest::LessEqual}) {
            auto package = make_package(wasm);
            auto &pass = package.passes.back();
            pass.depth_test = test;
            pass.vertex = R"(
                layout(location = 0) in highp vec2 position;
                layout(location = 1) in highp vec4 vertex_color;
                out highp vec2 hypr_uv;
                flat out highp int layer;
                void main() {
                    const vec2 points[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
                    vec2 p = points[gl_VertexID % 3] + 0.0001 * (position + vertex_color.xy);
                    gl_Position = vec4(p, 0.0, 1.0);
                    hypr_uv = position * 0.5 + 0.5;
                    layer = gl_VertexID / 3;
                }
            )";
            pass.fragment = R"(
                flat in highp int layer;
                layout(location = 0) out highp vec4 color;
                void main() {
                    gl_FragDepth = 0.25;
                    color = layer == 0 ? vec4(1, 0, 0, 1) : vec4(0, 1, 0, 1);
                }
            )";
            const auto values = parameter_values(package);
            Program program;
            Instance instance;
            std::string error;
            const bool prepared =
                values &&
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            if (!prepared)
                std::fprintf(stderr, "prepare lifecycle output depth: %s\n", error.c_str());
            CHECK(prepared);
            if (!prepared) continue;
            const bool initialized = instance.initialize(program, 32, 32, error);
            if (!initialized)
                std::fprintf(stderr, "initialize lifecycle output depth: %s\n", error.c_str());
            CHECK(initialized);
            if (!initialized) continue;
            TargetImage target(32, 32), other(48, 48);
            if (!target.valid || !other.valid) {
                CHECK(false);
                continue;
            }
            const Pixel expected =
                test == DepthTest::Less ? Pixel{255, 0, 0, 255} : Pixel{0, 255, 0, 255};
            if (!observe_project(instance, observation(1, Event::Open), *values, error)) continue;

            const auto initialAllocations = instance.statistics().allocations;
            CHECK(!instance.render_window(
                source.source, target.target, WindowDrawMode::Owner, 1, error));
            CHECK(instance.statistics().allocations == initialAllocations);
            CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
            target.target.private_output = PrivateOutput{32, 32, 32 * 32 * 4};
            auto mismatch = target.target;
            mismatch.texture = other.target.texture;
            CHECK(
                !instance.render_window(source.source, mismatch, WindowDrawMode::Owner, 1, error));
            mismatch = target.target;
            mismatch.private_output = PrivateOutput{16, 16, 32 * 32 * 4};
            CHECK(
                !instance.render_window(source.source, mismatch, WindowDrawMode::Owner, 1, error));
            mismatch = target.target;
            mismatch.private_output->ancillary_bytes = MAX_INSTANCE_BYTES;
            CHECK(
                !instance.render_window(source.source, mismatch, WindowDrawMode::Owner, 1, error));
            GLuint mip_texture = 0;
            glGenTextures(1, &mip_texture);
            glBindTexture(GL_TEXTURE_2D, mip_texture);
            glTexStorage2D(GL_TEXTURE_2D, 2, GL_RGBA8, 32, 32);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.target.framebuffer);
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mip_texture, 1);
            mismatch = target.target;
            mismatch.texture = mip_texture;
            mismatch.width = mismatch.height = 16;
            mismatch.private_output = PrivateOutput{16, 16, 16 * 16 * 4};
            CHECK(
                !instance.render_window(source.source, mismatch, WindowDrawMode::Owner, 1, error));
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.target.texture, 0);
            glDeleteTextures(1, &mip_texture);
            CHECK(instance.statistics().allocations == initialAllocations);

            GLuint caller_depth = 0;
            glGenRenderbuffers(1, &caller_depth);
            glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 32, 32);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.target.framebuffer);
            glFramebufferRenderbuffer(
                GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
            glDepthFunc(GL_GREATER);
            glDepthMask(GL_FALSE);
            glEnable(GL_DEPTH_TEST);
            target.fill(OLD_PIXEL);
            draw_probe::capture_framebuffer = true;
            const bool ownerDrawn =
                render(instance, source, target, WindowDrawMode::Owner, 1, error);
            CHECK(ownerDrawn);
            CHECK(!std::exchange(draw_probe::capture_framebuffer, false));
            const auto privateFramebuffer = draw_probe::framebuffer;
            CHECK(privateFramebuffer != 0 &&
                  privateFramebuffer != static_cast<GLint>(target.target.framebuffer));
            CHECK(pixel_is(target.pixel(8, 16), expected, "equal-depth primitive ordering"));
            GLint binding = 0, depth_attachment = 0, function = 0, renderbuffer = 0;
            GLboolean mask = GL_TRUE;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &binding);
            glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
            glGetIntegerv(GL_DEPTH_FUNC, &function);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
            CHECK(binding == static_cast<GLint>(target.target.framebuffer));
            CHECK(renderbuffer == static_cast<GLint>(caller_depth));
            CHECK(function == GL_GREATER && mask == GL_FALSE && glIsEnabled(GL_DEPTH_TEST));
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &depth_attachment);
            CHECK(depth_attachment == static_cast<GLint>(caller_depth));
            const auto allocated = instance.statistics().allocations;
            CHECK(allocated == initialAllocations + 1);
            if (ownerDrawn) {
                draw_probe::fail_next = true;
                CHECK(!instance.render_window(
                    source.source, target.target, WindowDrawMode::Replay, 1, error));
                CHECK(!std::exchange(draw_probe::fail_next, false));
            }
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &binding);
            glGetIntegerv(GL_DEPTH_FUNC, &function);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
            CHECK(binding == static_cast<GLint>(target.target.framebuffer));
            CHECK(function == GL_GREATER && mask == GL_FALSE && glIsEnabled(GL_DEPTH_TEST));
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &depth_attachment);
            CHECK(depth_attachment == static_cast<GLint>(caller_depth));

            target.target.origin_x = 4;
            target.target.origin_y = 7;
            target.target.width = target.target.height = 16;
            target.target.final_viewport = Clip{-4, -1, 32, 32};
            target.fill(OLD_PIXEL);
            const auto uploads = instance.statistics().upload_bytes;
            const auto calls = instance.wasm_statistics().host_calls;
            CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
            CHECK(pixel_is(target.pixel(8, 15),
                expected,
                "depth replay uses actual backing in cropped viewport"));
            CHECK(pixel_is(
                target.pixel(3, 15), OLD_PIXEL, "depth replay preserves pixels outside subdomain"));
            CHECK(instance.statistics().allocations == allocated);
            CHECK(instance.statistics().upload_bytes == uploads &&
                  instance.wasm_statistics().host_calls == calls);

            other.target.private_output = PrivateOutput{48, 48, 48 * 48 * 4};
            if (ownerDrawn && privateFramebuffer != 0) {
                const auto committed = instance.window_pose(WindowPoseSelection::Committed);
                const auto beforeUploads = instance.statistics().upload_bytes;
                const auto beforeCalls = instance.wasm_statistics().host_calls;
                renderbuffer_probe::fail_next = true;
                CHECK(!instance.render_window(
                    source.source, other.target, WindowDrawMode::Replay, 1, error));
                CHECK(!std::exchange(renderbuffer_probe::fail_next, false));
                CHECK(instance.window_pose(WindowPoseSelection::Committed) == committed);
                CHECK(committed && committed->tick == 1);
                CHECK(instance.statistics().upload_bytes == beforeUploads &&
                      instance.wasm_statistics().host_calls == beforeCalls);
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &binding);
                glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
                glGetIntegerv(GL_DEPTH_FUNC, &function);
                glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
                CHECK(binding == static_cast<GLint>(target.target.framebuffer));
                CHECK(renderbuffer == static_cast<GLint>(caller_depth));
                CHECK(function == GL_GREATER && mask == GL_FALSE && glIsEnabled(GL_DEPTH_TEST));
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(privateFramebuffer));
                GLint depth_type = 0, color_type = 0;
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                    GL_DEPTH_ATTACHMENT,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                    &depth_type);
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                    GL_COLOR_ATTACHMENT0,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                    &color_type);
                CHECK(depth_type == GL_RENDERBUFFER && color_type == GL_NONE);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(binding));
                const auto depthCalls = renderbuffer_probe::calls;
                target.fill(OLD_PIXEL);
                CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
                CHECK(pixel_is(target.pixel(8, 15),
                    expected,
                    "old depth remains reusable after failed resize"));
                CHECK(renderbuffer_probe::calls == depthCalls);
                CHECK(instance.statistics().allocations == allocated);
            }
            other.fill(OLD_PIXEL);
            CHECK(render(instance, source, other, WindowDrawMode::Replay, 1, error));
            CHECK(
                pixel_is(other.pixel(12, 24), expected, "separate target gets initialized depth"));
            CHECK(instance.statistics().allocations == allocated + 1);
            const auto alternatingDepthCalls = renderbuffer_probe::calls;
            target.fill(OLD_PIXEL);
            CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
            CHECK(pixel_is(target.pixel(8, 15),
                expected,
                "resized scratch does not retain another target depth"));
            for (unsigned iteration = 0; iteration < 3; ++iteration) {
                other.fill(OLD_PIXEL);
                CHECK(render(instance, source, other, WindowDrawMode::Replay, 1, error));
                CHECK(pixel_is(other.pixel(12, 24),
                    expected,
                    "alternating 48x48 target keeps initialized depth"));
                target.fill(OLD_PIXEL);
                CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
                CHECK(pixel_is(target.pixel(8, 15),
                    expected,
                    "alternating cropped 32x32 target keeps initialized depth"));
            }
            CHECK(renderbuffer_probe::calls == alternatingDepthCalls);

            target.target.origin_x = target.target.origin_y = 0;
            target.target.width = target.target.height = 32;
            target.target.final_viewport.reset();
            CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
            CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
            CHECK(observe_project(instance, observation(3, Event::Move), *values, error));
            target.target.private_clip = Clip{14, 0, 4, 32};
            target.fill(OLD_PIXEL);
            CHECK(render(instance, source, target, WindowDrawMode::Owner, 3, error));
            CHECK(pixel_is(
                target.pixel(15, 16), expected, "depth draw honors lifecycle clip interior"));
            CHECK(pixel_is(
                target.pixel(13, 16), {0, 0, 0, 0}, "depth draw cannot escape lifecycle clip"));
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.target.framebuffer);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glDeleteRenderbuffers(1, &caller_depth);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_LESS);
            glDisable(GL_DEPTH_TEST);
        }
    }

    // Final passes after the first (clear=false) depth-test against the earlier ones.
    void lifecycle_final_depth_shared(const std::string &wasm, const SourceImage &source) {
        auto package = make_package(wasm);
        auto &first = package.passes.back();
        first.depth_test = DepthTest::Less;
        first.clear = true;
        first.vertex = R"(
            layout(location = 0) in highp vec2 position;
            layout(location = 1) in highp vec4 vertex_color;
            out highp vec2 hypr_uv;
            void main() {
                const vec2 points[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
                vec2 p = points[gl_VertexID % 3] + 0.0001 * (position + vertex_color.xy);
                gl_Position = vec4(p, 0.0, 1.0);
                hypr_uv = position * 0.5 + 0.5;
            }
        )";
        first.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { gl_FragDepth = 0.25; color = vec4(1, 0, 0, 1); }
        )";
        auto second = first;
        second.name = "shared_depth_second";
        second.clear = false;
        second.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { gl_FragDepth = 0.25; color = vec4(0, 1, 0, 1); }
        )";
        package.passes.push_back(second);
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        TargetImage target(32, 32);
        std::string error;
        const bool ready =
            values && target.valid &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error) &&
            observe_project(instance, observation(1, Event::Open), *values, error);
        if (!ready) std::fprintf(stderr, "shared final depth setup: %s\n", error.c_str());
        CHECK(ready);
        if (!ready) return;
        target.target.private_output = PrivateOutput{32, 32, 32 * 32 * 4};
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "later final pass depth-tests against the first"));
        glDisable(GL_DEPTH_TEST);
    }

    std::uint32_t initial_rng(std::uint64_t acquisition_seed, std::uint64_t event_seed) {
        std::uint32_t state =
            static_cast<std::uint32_t>(acquisition_seed ^ event_seed ^ 0x9e3779b9U);
        return state == 0 ? 1U : state;
    }
    float expected_progress(std::uint32_t state, unsigned steps) {
        for (unsigned i = 0; i < steps; ++i) state = state * 1664525U + 1013904223U;
        return static_cast<float>(state >> 24) / 255.F;
    }

    std::uint64_t ancillary_capacity(const Instance &instance) {
        std::uint64_t low = 0;
        std::uint64_t high = MAX_INSTANCE_BYTES;
        while (low < high) {
            const auto middle = low + (high - low + 1) / 2;
            if (instance.fits_ancillary(middle))
                low = middle;
            else
                high = middle - 1;
        }
        return low;
    }

    Package make_first_owner_extent_package(std::string wasm) {
        Package package;
        package.version = 2;
        package.wasm = std::move(wasm);
        package.events = {Event::Open, Event::Move};
        package.window_lifecycle.emplace();
        WindowGpuUpdate gpu_update;
        gpu_update.extent_parameters = std::array<unsigned, 2>{0, 1};
        gpu_update.run_parameter = 2;
        package.window_lifecycle->gpu_update = gpu_update;

        Parameter width;
        width.name = "extent_width";
        width.initial.type = ValueType::Int;
        width.initial.integer = 1;
        width.minimum = 1;
        width.maximum = 255;
        Parameter height = width;
        height.name = "extent_height";
        Parameter run;
        run.name = "run_update";
        run.initial.type = ValueType::Bool;
        run.initial.integer = 0;
        Parameter feedback_delta;
        feedback_delta.name = "feedback_delta";
        feedback_delta.initial.type = ValueType::Int;
        feedback_delta.initial.integer = 1;
        feedback_delta.minimum = 0;
        feedback_delta.maximum = 16;
        package.parameters = {width, height, run, feedback_delta};

        Texture history;
        history.name = "history";
        history.ping_pong = true;
        history.first_owner_extent = true;
        package.textures.push_back(history);

        Pass initialize;
        initialize.name = "extent_begin";
        initialize.phase = Phase::Initialize;
        initialize.cpu = "extent_begin";
        initialize.clear = false;
        Pass observe;
        observe.name = "extent_observe";
        observe.phase = Phase::Update;
        observe.cpu = "extent_observe";
        observe.clear = false;
        Pass project;
        project.name = "extent_project";
        project.phase = Phase::Update;
        project.cpu = "extent_project";
        project.cpu_parameters = {0, 1, 2, 3};
        project.clear = false;

        Pass update;
        update.name = "extent_feedback";
        update.phase = Phase::Update;
        update.vertex = default_vertex();
        update.fragment = R"(
            uniform highp sampler2D previous;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = texture(previous, hypr_uv) + vec4(0.0, 0.0, 0.25, 0.5);
            }
        )";
        update.inputs = {
            Binding{"previous", Ref{ResourceKind::Texture, 0, Side::Read}},
        };
        update.outputs = {Ref{ResourceKind::Texture, 0, Side::Write}};
        // Blending observes the untouched write side without illegally binding
        // it as a resource input. On the first step it must start at zero.
        update.blend = BlendMode::Additive;
        update.clear = false;

        Pass render;
        render.name = "extent_present";
        render.vertex = default_vertex();
        render.fragment = R"(
            uniform highp sampler2D history_read;
            layout(location = 0) out highp vec4 color;
            void main() {
                ivec2 extent = textureSize(history_read, 0);
                color = vec4(vec2(extent) / 255.0, texelFetch(history_read, ivec2(0), 0).ba);
            }
        )";
        render.inputs = {
            Binding{"history_read", Ref{ResourceKind::Texture, 0, Side::Read}},
        };
        render.outputs = {Ref{ResourceKind::Output, 0, Side::Single}};
        render.clear = true;
        package.passes = {initialize, observe, project, update, render};
        return package;
    }

    Package make_field_feedback_package(std::string wasm) {
        auto package = make_first_owner_extent_package(std::move(wasm));
        package.textures.clear();
        package.window_lifecycle->gpu_update->extent_parameters.reset();
        package.fields.push_back(Field{
            .name = "feedback",
            .type = {hyprimate::compute::Element::Uint, 2},
            .domain = hyprimate::compute::Domain{1, 1, 1},
            .scale = std::nullopt,
            .lifetime = Lifetime::Persistent,
            .ping_pong = true,
        });

        package.passes.erase(package.passes.begin() + 3);
        package.passes[2].cpu = "feedback_project";
        Pass update;
        update.name = "feedback";
        update.phase = Phase::Update;
        update.compute = true;
        update.iterations = 3;
        update.kernel = R"(
            void kernel(ivec3 id, inout uvec2 output0) {
                output0 = hc_read_previous(id) + uvec2(uint(feedback_delta));
            }
        )";
        update.inputs = {Binding{"previous", Ref{ResourceKind::Field, 0, Side::Read}}};
        update.outputs = {Ref{ResourceKind::Field, 0, Side::Write}};
        update.clear = false;
        package.passes.insert(package.passes.begin() + 3, std::move(update));

        auto &render = package.passes.back();
        render.vertex = std::string(default_vertex());
        render.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vec4(vec2(hc_read_state(0)) / 255.0, 0.0, 1.0);
            }
        )";
        render.inputs = {Binding{"state", Ref{ResourceKind::Field, 0, Side::Read}}};
        render.outputs = {Ref{ResourceKind::Output, 0, Side::Single}};
        render.clear = true;
        return package;
    }

    void first_owner_extent(const std::string &wasm) {
        auto package = make_first_owner_extent_package(wasm);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared)
            std::fprintf(stderr, "prepare first-owner extent package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;

        Instance instance;
        const bool ready = instance.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        SourceImage source;
        const TargetImage target(32, 32);
        const TargetImage resized(48, 24);
        CHECK(target.valid && resized.valid);
        if (!target.valid || !resized.valid) return;

        const auto beforeAnyOwner = instance.statistics();
        CHECK(beforeAnyOwner.allocations == 0);
        CHECK(beforeAnyOwner.allocated_bytes == 0);
        const auto reservedCapacity = ancillary_capacity(instance);
        CHECK(instance.fits_ancillary(reservedCapacity));
        CHECK(!instance.fits_ancillary(reservedCapacity + 1));

        // This first Project is deliberately discarded; it must never size storage.
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        const auto firstStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(firstStage && firstStage->tick == 1);
        CHECK(instance.statistics().allocations == beforeAnyOwner.allocations);
        CHECK(instance.statistics().allocated_bytes == beforeAnyOwner.allocated_bytes);
        CHECK(ancillary_capacity(instance) == reservedCapacity);

        // A later Project replaces the discarded size. Alias rejection must happen
        // before reserving or installing any first-owner texture storage.
        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
        const auto secondStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(secondStage && secondStage->tick == 2);
        target.fill(OLD_PIXEL);
        const auto validSourceTexture = source.source.texture;
        source.source.texture = target.target.texture;
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(error == "invalid or aliased borrowed shader texture/framebuffer");
        CHECK(instance.statistics().allocations == beforeAnyOwner.allocations);
        CHECK(instance.statistics().allocated_bytes == beforeAnyOwner.allocated_bytes);
        CHECK(ancillary_capacity(instance) == reservedCapacity);
        CHECK(
            pixel_is(target.pixel(16, 16), OLD_PIXEL, "aliased source does not reserve or render"));
        source.source.texture = validSourceTexture;

        const auto *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
        if (extensions && std::string_view{extensions}.contains("GL_EXT_window_rectangles")) {
            const auto rectangles = reinterpret_cast<PFNGLWINDOWRECTANGLESEXTPROC>(
                eglGetProcAddress("glWindowRectanglesEXT"));
            CHECK(rectangles != nullptr);
            if (rectangles) {
                constexpr GLint rectangle[]{0, 0, 2, 2};
                rectangles(GL_INCLUSIVE_EXT, 1, rectangle);
                CHECK(!render(instance, source, target, WindowDrawMode::Owner, 2, error));
                CHECK(
                    error == "window lifecycle cannot run with active EXT_window_rectangles state");
                rectangles(GL_EXCLUSIVE_EXT, 0, nullptr);
                CHECK(instance.statistics().allocations == beforeAnyOwner.allocations);
                CHECK(pixel_is(
                    target.pixel(16, 16), OLD_PIXEL, "window rectangles do not consume Prime"));
            }
        }

        // Prime from Project two (9x7), whose run flag is explicitly false.
        const auto beforePrime = instance.statistics();
        const auto beforePrimeUpdate = beforePrime.update_passes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        const auto afterPrime = instance.statistics();
        constexpr std::uint64_t primeStorageBytes = 2U * 9U * 7U * 4U;
        CHECK(afterPrime.allocations == beforeAnyOwner.allocations + 2);
        CHECK(afterPrime.allocated_bytes == beforeAnyOwner.allocated_bytes + primeStorageBytes);
        CHECK(afterPrime.update_passes == beforePrimeUpdate);
        const auto installedCapacity = ancillary_capacity(instance);
        CHECK(installedCapacity > reservedCapacity);
        CHECK(instance.fits_ancillary(installedCapacity));
        CHECK(!instance.fits_ancillary(installedCapacity + 1));
        CHECK(pixel_is(
            target.pixel(8, 16), {9, 7, 0, 0}, "Prime begins with zeroed readable feedback"));

        // Project three changes the requested extent and enables one feedback step.
        // Both the window capture and presentation target are now resized.
        CHECK(observe_project(instance,
            observation(3, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
            *values,
            error));
        const auto beforePositiveStep = instance.statistics();
        resized.fill(OLD_PIXEL);
        CHECK(render(instance, source, resized, WindowDrawMode::Owner, 3, error));
        const auto afterPositiveStep = instance.statistics();
        CHECK(afterPositiveStep.update_passes == beforePositiveStep.update_passes + 1);
        CHECK(afterPositiveStep.allocations == afterPrime.allocations);
        CHECK(afterPositiveStep.allocated_bytes == afterPrime.allocated_bytes);
        CHECK(ancillary_capacity(instance) == installedCapacity);
        CHECK(pixel_is(resized.pixel(8, 12),
            {9, 7, 64, 128},
            "resized owner advances readable feedback once"));

        // Replay and duplicate ownership are reads of the same committed state.
        const auto afterStepUpdateCount = afterPositiveStep.update_passes;
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 3, error));
        CHECK(instance.statistics().update_passes == afterStepUpdateCount);
        CHECK(instance.statistics().allocations == afterPrime.allocations);
        CHECK(instance.statistics().allocated_bytes == afterPrime.allocated_bytes);
        CHECK(
            pixel_is(target.pixel(8, 16), {9, 7, 64, 128}, "replay preserves feedback and extent"));
        resized.fill(OLD_PIXEL);
        CHECK(render(instance, source, resized, WindowDrawMode::Owner, 3, error));
        CHECK(instance.statistics().update_passes == afterStepUpdateCount);
        CHECK(instance.statistics().allocations == afterPrime.allocations);
        CHECK(instance.statistics().allocated_bytes == afterPrime.allocated_bytes);
        CHECK(pixel_is(resized.pixel(8, 12),
            {9, 7, 64, 128},
            "duplicate owner preserves feedback and extent"));

        // A late stage that misses its owner, followed by a bypass observation,
        // cannot resize the installed group or consume its committed feedback.
        CHECK(observe_project(instance, observation(4, Event::Move), *values, error));
        const auto lateStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(lateStage && lateStage->tick == 4);
        const auto afterLateProject = instance.statistics();
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 3, error));
        CHECK(instance.statistics().update_passes == afterLateProject.update_passes);
        CHECK(instance.statistics().allocations == afterPrime.allocations);
        CHECK(instance.statistics().allocated_bytes == afterPrime.allocated_bytes);
        CHECK(pixel_is(
            target.pixel(8, 16), {9, 7, 64, 128}, "late missed stage cannot alter storage"));

        auto bypass = observation(5, Event::Move);
        bypass.flags |= HyprimateWindowWorkspaceBypass;
        CHECK(observe_only(instance, bypass, *values, error));
        CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        const auto afterBypass = instance.statistics();
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 5, error));
        CHECK(instance.statistics().update_passes == afterBypass.update_passes);
        CHECK(instance.statistics().allocations == afterPrime.allocations);
        CHECK(instance.statistics().allocated_bytes == afterPrime.allocated_bytes);
        target.fill(OLD_PIXEL);
        CHECK(!render(instance, source, target, WindowDrawMode::Replay, 3, error));
        CHECK(pixel_is(
            target.pixel(8, 16), OLD_PIXEL, "bypass revokes replay without mutating storage"));
        CHECK(observe_project(instance,
            observation(6, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
            *values,
            error));
        const auto beforeSecondStep = instance.statistics();
        resized.fill(OLD_PIXEL);
        CHECK(render(instance, source, resized, WindowDrawMode::Owner, 6, error));
        const auto afterSecondStep = instance.statistics();
        CHECK(afterSecondStep.update_passes == beforeSecondStep.update_passes + 1);
        CHECK(afterSecondStep.allocations == afterPrime.allocations);
        CHECK(afterSecondStep.allocated_bytes == afterPrime.allocated_bytes);
        CHECK(pixel_is(resized.pixel(8, 12),
            {9, 7, 128, 255},
            "new owner advances feedback from the prior committed value"));
        resized.fill(OLD_PIXEL);
        CHECK(render(instance, source, resized, WindowDrawMode::Replay, 6, error));
        CHECK(instance.statistics().update_passes == afterSecondStep.update_passes);
        CHECK(pixel_is(resized.pixel(8, 12),
            {9, 7, 128, 255},
            "replay does not advance the second feedback step"));
        CHECK(render(instance, source, resized, WindowDrawMode::Owner, 6, error));
        CHECK(instance.statistics().update_passes == afterSecondStep.update_passes);
        CHECK(pixel_is(resized.pixel(8, 12),
            {9, 7, 128, 255},
            "duplicate owner does not advance the second feedback step"));

        Instance failed;
        CHECK(failed.initialize(program, 32, 32, error));
        CHECK(observe_project(failed, observation(1, Event::Open), *values, error));
        target.fill(OLD_PIXEL);
        texture_probe::fail_next = true;
        CHECK(!render(failed, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(!std::exchange(texture_probe::fail_next, false));
        CHECK(error.starts_with("allocating first-owner texture"));
        CHECK(texture_probe::rejected_name > 0 &&
              !glIsTexture(static_cast<GLuint>(texture_probe::rejected_name)));
        CHECK(failed.statistics().allocated_bytes == 0);
        CHECK(failed.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(pixel_is(target.pixel(8, 16),
            OLD_PIXEL,
            "failed first storage leaves publication target untouched"));
    }

    void canonical_receipt_policy() {
        using hyprimate::shader::canonical_receipt_viewport;
        CHECK(canonical_receipt_viewport(true, false, 0));
        CHECK(canonical_receipt_viewport(true, false, 1));
        CHECK(canonical_receipt_viewport(true, false, 2));
        CHECK(canonical_receipt_viewport(true, false, 3));
        CHECK(!canonical_receipt_viewport(false, true, 3));
        CHECK(!canonical_receipt_viewport(true, true, 0));
        CHECK(!canonical_receipt_viewport(true, true, 1));
        CHECK(!canonical_receipt_viewport(true, true, 2));
        CHECK(canonical_receipt_viewport(true, true, 3));
        using hyprimate::shader::mapped_worker_isolated_sampling;
        CHECK(!mapped_worker_isolated_sampling(false, 3, false));
        CHECK(!mapped_worker_isolated_sampling(true, 0, false));
        CHECK(!mapped_worker_isolated_sampling(true, 1, false));
        CHECK(!mapped_worker_isolated_sampling(true, 2, false));
        CHECK(!mapped_worker_isolated_sampling(true, 3, true));
        CHECK(mapped_worker_isolated_sampling(true, 3, false));
    }

    void cropped_receipt_viewport(const std::string &wasm, const SourceImage &source) {
        auto package = make_package(wasm);
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vec4(hypr_window_uv(), hypr_target_size.x / 64.0, 1.0) * vertex_tint.a;
            }
        )";
        const auto values = parameter_values(package);
        std::string error;
        Program program;
        CHECK(values &&
              program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        TargetImage full(32, 32), cropped(32, 32);
        if (!values || !full.valid || !cropped.valid ||
            !instance.initialize(program, 32, 32, error)) {
            CHECK(false);
            return;
        }
        full.target.domain = cropped.target.domain = {0.F, 0.F, 0.8F, 0.9F};
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(render(instance, source, full, WindowDrawMode::Owner, 1, error));
        const auto committed = full.pixel(12, 16);
        CHECK(
            pixel_is(committed, {80, 118, 128, 255}, "full pose reads expected receipt uniforms"));
        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));

        cropped.target.origin_x = 4;
        cropped.target.origin_y = 7;
        cropped.target.width = cropped.target.height = 16;
        cropped.target.final_viewport = Clip{-4, -1, 32, 32};
        cropped.fill(OLD_PIXEL);
        CHECK(render(instance, source, cropped, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            cropped.pixel(8, 15), committed, "cropped replay retains selected viewport math"));
        CHECK(pixel_is(
            cropped.pixel(3, 15), OLD_PIXEL, "viewport cannot write left of physical target"));
        CHECK(pixel_is(
            cropped.pixel(8, 6), OLD_PIXEL, "viewport cannot clear below physical target"));
        CHECK(pixel_is(
            cropped.pixel(20, 15), OLD_PIXEL, "viewport cannot write right of physical target"));
    }

    void physical_viewport_replay(const std::string &wasm, const SourceImage &source) {
        auto package = make_package(wasm);
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                vec2 uv = hypr_physical_window_uv();
                color = vec4(uv.x >= 0.0 && uv.x <= 1.0 ? 1.0 : 0.0,
                             uv.y >= 0.0 && uv.y <= 1.0 ? 1.0 : 0.0, 0.0, 1.0) * vertex_tint.a;
            }
        )";
        const auto values = parameter_values(package);
        std::string error;
        Program program;
        CHECK(values &&
              program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        TargetImage full(32, 32), cropped(32, 32);
        if (!values || !full.valid || !cropped.valid ||
            !instance.initialize(program, 32, 32, error)) {
            CHECK(false);
            return;
        }
        const PhysicalPlacement placement{
            {100.F, 120.F}, {108.5000152587890625F, 135.5000152587890625F, 10.000001F, 5.000001F}};
        full.target.physical_placement = cropped.target.physical_placement = placement;
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(render(instance, source, full, WindowDrawMode::Owner, 1, error));
        const auto upperLeft = full.pixel(8, 15);
        const auto upperRight = full.pixel(9, 15);
        const auto lowerLeft = full.pixel(8, 16);
        const auto lowerRight = full.pixel(9, 16);
        CHECK(pixel_is(
            upperLeft, {0, 0, 0, 255}, "physical coordinates outside both fractional edges"));
        CHECK(pixel_is(
            upperRight, {255, 0, 0, 255}, "physical coordinates inside fractional x edge"));
        CHECK(
            pixel_is(lowerLeft, {0, 255, 0, 255}, "physical coordinates inside fractional y edge"));
        CHECK(pixel_is(
            lowerRight, {255, 255, 0, 255}, "physical coordinates inside both fractional edges"));
        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
        cropped.target.origin_x = 4;
        cropped.target.origin_y = 7;
        cropped.target.width = cropped.target.height = 16;
        cropped.target.final_viewport = Clip{-4, -1, 32, 32};
        cropped.fill(OLD_PIXEL);
        CHECK(render(instance, source, cropped, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(cropped.pixel(8, 15), upperLeft, "clipped replay outside both edges"));
        CHECK(pixel_is(cropped.pixel(9, 15), upperRight, "clipped replay inside x edge"));
        CHECK(pixel_is(cropped.pixel(8, 16), lowerLeft, "clipped replay inside y edge"));
        CHECK(pixel_is(cropped.pixel(9, 16), lowerRight, "clipped replay inside both edges"));
        CHECK(pixel_is(cropped.pixel(3, 16), OLD_PIXEL, "clipped replay stays within target"));
        cropped.target.final_viewport = Clip{2, 3, 28, 28};
        cropped.fill(OLD_PIXEL);
        CHECK(render(instance, source, cropped, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(cropped.pixel(8, 15), upperLeft, "offset replay outside both edges"));
        CHECK(pixel_is(cropped.pixel(9, 15), upperRight, "offset replay inside x edge"));
        CHECK(pixel_is(cropped.pixel(8, 16), lowerLeft, "offset replay inside y edge"));
        CHECK(pixel_is(cropped.pixel(9, 16), lowerRight, "offset replay inside both edges"));
    }

    void lifecycle_input_projection(const std::string &wasm, const SourceImage &source) {
        auto package = make_package(wasm);
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vec4(hypr_window_body.x / 16.0, hypr_window_goal_body.x / 32.0,
                    hypr_window_cursor_valid && hypr_drag_velocity_valid ?
                        (hypr_window_cursor.x + hypr_drag_velocity.x) / 32.0 : 0.0, 1.0)
                    * vertex_tint.a;
            }
        )";
        const auto values = parameter_values(package);
        std::string error;
        Program program;
        CHECK(values &&
              program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        const TargetImage target(32, 32);
        if (!values || !target.valid || !instance.initialize(program, 32, 32, error)) {
            CHECK(false);
            return;
        }
        auto first = observation(1, Event::Open);
        first.body[0] = 4;
        first.goal_body[0] = 16;
        first.pointer[0] = 12;
        first.motion_flags = HyprimateWindowMotionSample;
        std::copy(std::begin(first.body), std::end(first.body), std::begin(first.motion_from_body));
        std::copy(std::begin(first.body), std::end(first.body), std::begin(first.motion_body));
        std::copy(std::begin(first.capture),
            std::end(first.capture),
            std::begin(first.motion_from_capture));
        std::copy(
            std::begin(first.capture), std::end(first.capture), std::begin(first.motion_capture));
        first.motion_body[0] += 4;
        first.sample_s = .5;
        double xy[2]{};
        CHECK(hyprimate_window_local_cursor(&first, xy) && xy[0] == 8);
        CHECK(hyprimate_window_drag_velocity(&first, xy) && xy[0] == 8);
        CHECK(observe_project(instance, first, *values, error));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(target.pixel(8, 16), {64, 128, 128, 255}, "Project inputs reach raster"));
        auto second = observation(2, Event::Move);
        second.flags &= ~HyprimateWindowPointerValid;
        second.pointer[0] = second.pointer[1] = 0;
        second.sample_s = .5;
        CHECK(!hyprimate_window_local_cursor(&second, xy) && xy[0] == 0 && xy[1] == 0);
        CHECK(hyprimate_window_drag_velocity(&second, xy) && xy[0] == 0 && xy[1] == 0);
        second.sample_s = 0;
        CHECK(!hyprimate_window_drag_velocity(&second, xy) && xy[0] == 0 && xy[1] == 0);
        CHECK(observe_project(instance, second, *values, error));
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(target.pixel(8, 16), {64, 128, 128, 255}, "replay retains Project inputs"));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(
            pixel_is(target.pixel(16, 16), {0, 0, 0, 255}, "missing inputs stay invalid and zero"));
        auto validity_package = make_package(wasm);
        validity_package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vec4(hypr_window_cursor_valid ? 1.0 : 0.0,
                    hypr_drag_velocity_valid ? 1.0 : 0.0, 0.0, 1.0) * vertex_tint.a;
            }
        )";
        Program validity_program;
        CHECK(validity_program.initialize_window(
            std::move(validity_package), *values, error, eglGetProcAddress));
        Instance validity;
        CHECK(validity.initialize(validity_program, 32, 32, error));
        CHECK(observe_project(validity, first, *values, error));
        CHECK(render(validity, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(
            target.pixel(8, 16), {255, 255, 0, 255}, "validity-only uniforms request inputs"));
        auto unused_package = make_package(wasm);
        Program unused_program;
        CHECK(unused_program.initialize_window(
            std::move(unused_package), *values, error, eglGetProcAddress));
        Instance unused;
        CHECK(unused.initialize(unused_program, 32, 32, error));
        CHECK(observe_project(unused, first, *values, error));
        const auto *unused_pose = unused.window_pose(WindowPoseSelection::Staged);
        CHECK(unused_pose && unused_pose->frame.window_body[0] == 0 &&
              !unused_pose->frame.window_cursor_valid && !unused_pose->frame.drag_velocity_valid);
    }

    void clipped_receipt_point_raster(const std::string &wasm, const SourceImage &source) {
        auto package = make_package(wasm);
        package.meshes[0].primitive = Primitive::Points;
        package.passes.back().vertex = R"(
            in highp vec2 position;
            in highp vec4 vertex_color;
            out highp vec2 hypr_uv;
            out highp vec4 vertex_tint;
            void main() {
                gl_Position = vec4(vec2(0.95, 0.0) + position * 0.01, 0.0, 1.0);
                gl_PointSize = 8.0;
                hypr_uv = position * 0.5 + 0.5;
                vertex_tint = vertex_color;
            }
        )";
        const auto values = parameter_values(package);
        std::string error;
        Program program;
        CHECK(values &&
              program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        TargetImage target(32, 32);
        if (!values || !target.valid || !instance.initialize(program, 32, 32, error)) {
            CHECK(false);
            return;
        }
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        target.target.final_viewport = Clip{6, 8, 8, 16};
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(target.pixel(13, 16), {128, 0, 0, 128}, "point reaches the viewport edge"));
        CHECK(pixel_is(
            target.pixel(14, 16), {0, 0, 0, 0}, "point cannot cross the selected receipt"));
    }

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    void smoke_live_timing(const std::string &wasm, SourceImage &source, bool enabled) {
        const auto *setting = std::getenv("HYPRIMATE_WINDOW_PRIVATE_DIAGNOSTICS");
        CHECK(enabled ? setting && std::string_view{setting} == "timing" : setting == nullptr);
        auto package = make_first_owner_extent_package(wasm);
        package.events.push_back(Event::Close);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        Instance instance;
        TargetImage target(32, 32);
        std::string error;
        if (!program.initialize_window(std::move(package), *values, error, eglGetProcAddress) ||
            !instance.initialize(program, 32, 32, error) || !target.valid) {
            std::fprintf(stderr, "live timing fixture setup: %s\n", error.c_str());
            CHECK(false);
            return;
        }
        FILE *log = std::tmpfile();
        const int saved = dup(STDERR_FILENO);
        if (!log || saved < 0 || dup2(fileno(log), STDERR_FILENO) < 0) {
            if (saved >= 0) close(saved);
            if (log) std::fclose(log);
            CHECK(false);
            return;
        }
        auto draw_owner = [&](std::uint64_t tick) {
            finish_probe::calls = 0;
            finish_probe::active = true;
            const bool ok = render(instance, source, target, WindowDrawMode::Owner, tick, error);
            finish_probe::active = false;
            CHECK(ok);
            return finish_probe::calls;
        };
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(draw_owner(1) == 0);
        for (std::uint64_t tick = 2; tick <= 7; ++tick) {
            auto input = observation(tick, Event::Close);
            input.previous_event = tick == 2 ? HyprimateOpen : HyprimateClose;
            CHECK(observe_project(instance, input, *values, error));
            const auto finishes = draw_owner(tick);
            CHECK(finishes == (enabled && tick <= 5 ? (tick == 2 ? 2U : 4U) : 0U));
            if (tick == 2) {
                const auto pixel = target.pixel(8, 16);
                const auto before = instance.statistics();
                finish_probe::calls = 0;
                finish_probe::active = true;
                CHECK(render(instance, source, target, WindowDrawMode::Replay, tick, error));
                finish_probe::active = false;
                CHECK(finish_probe::calls == 0);
                CHECK(target.pixel(8, 16) == pixel);
                CHECK(instance.statistics().update_passes == before.update_passes);
            }
        }
        std::fflush(stderr);
        dup2(saved, STDERR_FILENO);
        close(saved);
        std::rewind(log);
        std::string output;
        char buffer[1024];
        while (const auto n = std::fread(buffer, 1, sizeof(buffer), log)) output.append(buffer, n);
        std::fclose(log);
        auto count = [&](std::string_view needle) {
            unsigned found = 0;
            for (std::size_t pos = 0; (pos = output.find(needle, pos)) != std::string::npos;
                pos += needle.size())
                ++found;
            return found;
        };
        CHECK(count("smoke-live-frame number=") == (enabled ? 4U : 0U));
        CHECK(count("smoke-live-composite ") == (enabled ? 4U : 0U));
        CHECK(count("smoke-live-update ran=0") == (enabled ? 1U : 0U));
        CHECK(count("smoke-live-update ran=1") == (enabled ? 3U : 0U));
        CHECK(count("smoke-live-first-owner ") == (enabled ? 4U : 0U));
    }

    void diagnostic_committed_replay(const std::string &wasm, SourceImage &source) {
        auto package = make_first_owner_extent_package(wasm);
        package.window_lifecycle->gpu_update.reset();
        package.textures[0].first_owner_extent = false;
        Pass update;
        update.name = "pressure";
        update.phase = Phase::Update;
        update.vertex = default_vertex();
        update.fragment = R"(
            uniform highp sampler2D previous;
            layout(location = 0) out highp vec4 color;
            void main() { color = 0.5 * texture(previous, hypr_uv) + vec4(0.125, 0.0, 0.0, 0.5); }
        )";
        update.inputs = {Binding{"previous", Ref{ResourceKind::Texture, 0, Side::Read}}};
        update.outputs = {Ref{ResourceKind::Texture, 0, Side::Write}};
        update.iterations = 22;
        update.clear = false;
        auto other_update = update;
        other_update.name = "other_solver";
        other_update.iterations = 5;
        package.passes[3] = std::move(update);
        package.passes.insert(package.passes.begin() + 4, std::move(other_update));
        auto &final = package.passes.back();
        final.mesh = -1;
        final.vertex = default_vertex();
        final.fragment = R"(
            uniform highp sampler2D history;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(history, hypr_uv); }
        )";
        final.inputs = {Binding{"history", Ref{ResourceKind::Texture, 0, Side::Read}}};
        auto alternate = package;
        alternate.path = "different/package/path";
        alternate.passes.back().fragment = R"(
            uniform highp sampler2D history;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(history, hypr_uv).grba; }
        )";
        auto incompatible = alternate;
        incompatible.parameters[0].maximum = 256.0;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program original, other, rejected;
        const bool prepared =
            original.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            other.initialize_window(std::move(alternate), *values, error, eglGetProcAddress) &&
            rejected.initialize_window(std::move(incompatible), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "prepare diagnostic replay: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        TargetImage target(32, 32);
        CHECK(target.valid);
        if (!target.valid || !instance.initialize(original, 32, 32, error)) {
            CHECK(false);
            return;
        }
        if (!observe_project(instance, observation(1, Event::Open), *values, error)) return;
        instance.diagnostic_timing(true);
        if (!render(instance, source, target, WindowDrawMode::Owner, 1, error)) {
            CHECK(false);
            return;
        }
        const auto timing = instance.diagnostic_timing();
        CHECK(timing.pressure_draws == 22);
        CHECK(timing.other_solver_draws == 5);
        CHECK(timing.solver_draws == 27);
        CHECK(timing.composite_draws == 1);
        const auto original_pixel = target.pixel(16, 16);
        CHECK(pixel_is(original_pixel, {64, 0, 0, 255}, "diagnostic committed owner"));
        Values committed;
        CHECK(instance.diagnostic_committed_values(committed));
        const auto stats = instance.statistics();
        const auto wasm_stats = instance.wasm_statistics();
        if (!observe_project(instance, observation(2, Event::Move), *values, error)) return;
        const auto staged_stats = instance.statistics();
        const auto staged_wasm_stats = instance.wasm_statistics();
        GLint framebuffer = 0, program = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        CHECK(instance.diagnostic_replay(other, source.source, target.target, 1, true, error));
        CHECK(
            pixel_is(target.pixel(16, 16), {0, 64, 0, 255}, "alternate samples committed history"));
        CHECK(instance.diagnostic_replay_timing().composite_draws == 1);
        CHECK(instance.diagnostic_replay(original, source.source, target.target, 1, true, error));
        CHECK(target.pixel(16, 16) == original_pixel);
        CHECK(instance.diagnostic_replay(other, source.source, target.target, 1, false, error));
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 64, 0, 255},
            "visual-only alternate samples committed history"));
        CHECK(instance.diagnostic_replay_timing().solver_draws == 0);
        CHECK(instance.diagnostic_replay_timing().composite_draws == 0);
        CHECK(instance.diagnostic_replay(original, source.source, target.target, 1, false, error));
        CHECK(target.pixel(16, 16) == original_pixel);
        CHECK(instance.diagnostic_replay_timing().composite_draws == 0);
        Values after;
        CHECK(instance.diagnostic_committed_values(after));
        CHECK(after == committed);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) &&
              instance.window_pose(WindowPoseSelection::Committed)->tick == 1);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) &&
              instance.window_pose(WindowPoseSelection::Staged)->tick == 2);
        CHECK(instance.statistics().draws == staged_stats.draws);
        CHECK(instance.statistics().update_passes == staged_stats.update_passes);
        CHECK(instance.statistics().render_passes == staged_stats.render_passes);
        CHECK(instance.statistics().upload_bytes == staged_stats.upload_bytes);
        CHECK(instance.wasm_statistics().host_calls == staged_wasm_stats.host_calls);
        CHECK(instance.diagnostic_timing().solver_draws == timing.solver_draws);
        CHECK(instance.diagnostic_timing().clear_wall_ms == timing.clear_wall_ms);
        CHECK(instance.diagnostic_timing().composite_wall_ms == timing.composite_wall_ms);
        GLint restored_framebuffer = 0, restored_program = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &restored_framebuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &restored_program);
        CHECK(restored_framebuffer == framebuffer);
        CHECK(restored_program == program);
        target.fill(OLD_PIXEL);
        CHECK(!instance.diagnostic_replay(rejected, source.source, target.target, 1, true, error));
        CHECK(target.pixel(16, 16) == OLD_PIXEL);
        CHECK(instance.statistics().draws == staged_stats.draws);
        CHECK(instance.wasm_statistics().host_calls == staged_wasm_stats.host_calls);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(instance.diagnostic_timing().solver_draws == 27);
        CHECK(instance.statistics().draws == stats.draws + 28);
        CHECK(instance.wasm_statistics().host_calls >= wasm_stats.host_calls);
    }
    void diagnostic_solver_trials(const std::string &wasm, SourceImage &source) {
        auto package = make_first_owner_extent_package(wasm);
        auto different_defaults = package;
        auto incompatible = package;
        incompatible.parameters[0].maximum = 254;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        auto alternate_values = *values;
        alternate_values[3].integer = 4;
        Program program, alternate_program, rejected_program;
        std::string error;
        if (!program.initialize_window(std::move(package), *values, error, eglGetProcAddress) ||
            !alternate_program.initialize_window(
                std::move(different_defaults), alternate_values, error, eglGetProcAddress) ||
            !rejected_program.initialize_window(
                std::move(incompatible), *values, error, eglGetProcAddress)) {
            CHECK(false);
            return;
        }
        Instance canonical, control, first, second, rejected;
        TargetImage owner_target(32, 32), control_target(32, 32), a_target(32, 32),
            b_target(32, 32);
        if (!owner_target.valid || !control_target.valid || !a_target.valid || !b_target.valid ||
            !canonical.initialize(program, 32, 32, error) ||
            !control.initialize(program, 32, 32, error) ||
            !first.initialize(program, 32, 32, error) ||
            !second.initialize(alternate_program, 32, 32, error) ||
            !rejected.initialize(rejected_program, 32, 32, error)) {
            CHECK(false);
            return;
        }
        for (auto *instance : {&canonical, &control}) {
            auto &target = instance == &canonical ? owner_target : control_target;
            CHECK(observe_project(*instance, observation(1, Event::Open), *values, error));
            CHECK(observe_project(*instance, observation(2, Event::Move), *values, error));
            CHECK(render(*instance, source, target, WindowDrawMode::Owner, 2, error));
            CHECK(observe_project(*instance, observation(3, Event::Move), *values, error));
        }
        DiagnosticSolverSample rejected_sample;
        CHECK(!rejected.diagnostic_solver_reset(canonical, 3, error));
        CHECK(!rejected.diagnostic_solver_sample(
            source.source, a_target.target, rejected_sample, error, false));
        const auto before = canonical.statistics();
        DiagnosticTextureImage original, copied, updated, opposite, after;
        CHECK(canonical.diagnostic_solver_read_texture("history", original, error));
        {
            constexpr std::array<GLenum, 4> pack_names{
                GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
            std::array<GLint, 4> prior_pack{}, restored_pack{};
            GLint prior_read = 0, prior_draw = 0, prior_pbo = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prior_read);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prior_draw);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prior_pbo);
            for (std::size_t i = 0; i < pack_names.size(); ++i)
                glGetIntegerv(pack_names[i], &prior_pack[i]);
            GLuint pbo = 0;
            glGenBuffers(1, &pbo);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
            glBufferData(GL_PIXEL_PACK_BUFFER, 4096, nullptr, GL_STREAM_READ);
            glPixelStorei(GL_PACK_ALIGNMENT, 8);
            glPixelStorei(GL_PACK_ROW_LENGTH, 16);
            glPixelStorei(GL_PACK_SKIP_ROWS, 2);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 3);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, owner_target.target.framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, b_target.target.framebuffer);
            CHECK(canonical.diagnostic_solver_read_texture("history", copied, error));
            CHECK(first.diagnostic_solver_reset(canonical, 3, error));
            CHECK(!first.diagnostic_solver_read_texture("missing", copied, error));
            GLint read = 0, draw = 0, bound_pbo = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &bound_pbo);
            for (std::size_t i = 0; i < pack_names.size(); ++i)
                glGetIntegerv(pack_names[i], &restored_pack[i]);
            CHECK(read == static_cast<GLint>(owner_target.target.framebuffer));
            CHECK(draw == static_cast<GLint>(b_target.target.framebuffer));
            CHECK(bound_pbo == static_cast<GLint>(pbo));
            CHECK((restored_pack == std::array<GLint, 4>{8, 16, 2, 3}));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, prior_read);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prior_draw);
            for (std::size_t i = 0; i < pack_names.size(); ++i)
                glPixelStorei(pack_names[i], prior_pack[i]);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, prior_pbo);
            glDeleteBuffers(1, &pbo);
        }
        CHECK(first.diagnostic_solver_reset(canonical, 3, error));
        CHECK(first.diagnostic_solver_read_texture("history", copied, error));
        CHECK(copied.pixels == original.pixels && copied.other_pixels == original.other_pixels &&
              copied.read_side == original.read_side);
        CHECK(second.diagnostic_solver_reset(canonical, 3, error));
        GLint framebuffer = 0, program_binding = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program_binding);
        DiagnosticSolverSample a, b;
        finish_probe::calls = 0;
        finish_probe::active = true;
        CHECK(first.diagnostic_solver_sample(source.source, a_target.target, a, error, false));
        finish_probe::active = false;
        CHECK(finish_probe::calls == 0);
        CHECK(!a.timing_measured && a.tick == 3 && a.update_draws == 1 && a.composite_draws == 1);
        CHECK(first.diagnostic_solver_read_texture("history", updated, error));
        CHECK(updated.read_side != original.read_side && updated.pixels != original.pixels);
        CHECK(second.diagnostic_solver_sample(source.source, b_target.target, b, error, false));
        CHECK(second.diagnostic_solver_read_texture("history", opposite, error));
        CHECK(updated.pixels == opposite.pixels && updated.other_pixels == opposite.other_pixels &&
              updated.read_side == opposite.read_side);
        CHECK(a_target.pixel(16, 16) == b_target.pixel(16, 16));
        CHECK(second.diagnostic_solver_reset(canonical, 3, error));
        CHECK(first.diagnostic_solver_reset(canonical, 3, error));
        CHECK(second.diagnostic_solver_sample(source.source, b_target.target, b, error, false));
        CHECK(first.diagnostic_solver_sample(source.source, a_target.target, a, error, false));
        CHECK(first.diagnostic_solver_read_texture("history", copied, error));
        CHECK(copied.pixels == updated.pixels && copied.other_pixels == updated.other_pixels &&
              copied.read_side == updated.read_side);
        CHECK(first.diagnostic_solver_reset(canonical, 3, error));
        finish_probe::calls = 0;
        finish_probe::active = true;
        CHECK(first.diagnostic_solver_sample(source.source, a_target.target, a, error, true));
        finish_probe::active = false;
        CHECK(finish_probe::calls == 4);
        CHECK(a.timing_measured && a.update_draws == 1 && a.composite_draws == 1);
        CHECK(!first.diagnostic_solver_reset(canonical, 99, error));
        CHECK(!first.diagnostic_solver_sample(source.source, a_target.target, a, error, false));
        CHECK(!first.diagnostic_solver_read_texture("history", copied, error));
        CHECK(first.diagnostic_solver_reset(canonical, 3, error));
        Source aliased = source.source;
        aliased.texture = a_target.target.texture;
        CHECK(!first.diagnostic_solver_sample(aliased, a_target.target, a, error, false));
        CHECK(!first.diagnostic_solver_sample(source.source, a_target.target, a, error, false));
        CHECK(canonical.diagnostic_solver_read_texture("history", after, error));
        CHECK(after.pixels == original.pixels && after.other_pixels == original.other_pixels &&
              after.read_side == original.read_side);
        CHECK(canonical.statistics().draws == before.draws);
        CHECK(canonical.window_pose(WindowPoseSelection::Committed)->tick == 2);
        CHECK(canonical.window_pose(WindowPoseSelection::Staged)->tick == 3);
        GLint restored_framebuffer = 0, restored_program = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &restored_framebuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &restored_program);
        CHECK(restored_framebuffer == framebuffer && restored_program == program_binding);
        CHECK(render(canonical, source, owner_target, WindowDrawMode::Owner, 3, error));
        CHECK(render(control, source, control_target, WindowDrawMode::Owner, 3, error));
        CHECK(owner_target.pixel(16, 16) == control_target.pixel(16, 16));
        CHECK(canonical.diagnostic_solver_read_texture("history", after, error));
        CHECK(control.diagnostic_solver_read_texture("history", opposite, error));
        CHECK(after.pixels == opposite.pixels && after.other_pixels == opposite.other_pixels &&
              after.read_side == opposite.read_side);
        CHECK(observe_project(canonical, observation(4, Event::Move), *values, error));
        CHECK(observe_project(control, observation(4, Event::Move), *values, error));
        CHECK(first.diagnostic_solver_reset(canonical, 4, error));
        CHECK(first.diagnostic_solver_read_texture("history", copied, error));
        CHECK(copied.pixels == after.pixels && copied.other_pixels == after.other_pixels &&
              copied.read_side == after.read_side);
        CHECK(first.diagnostic_solver_sample(source.source, a_target.target, a, error, false));
        CHECK(first.diagnostic_solver_read_texture("history", updated, error));
        CHECK(render(control, source, control_target, WindowDrawMode::Owner, 4, error));
        CHECK(control.diagnostic_solver_read_texture("history", opposite, error));
        CHECK(updated.pixels == opposite.pixels && updated.other_pixels == opposite.other_pixels &&
              updated.read_side == opposite.read_side);
        CHECK(a_target.pixel(16, 16) == control_target.pixel(16, 16));
        {
            auto buffered = make_package(wasm);
            const auto buffered_values = parameter_values(buffered);
            Program buffered_program;
            Instance buffered_owner, buffered_scratch;
            CHECK(buffered_values.has_value());
            if (buffered_values &&
                buffered_program.initialize_window(
                    std::move(buffered), *buffered_values, error, eglGetProcAddress) &&
                buffered_owner.initialize(buffered_program, 32, 32, error) &&
                buffered_scratch.initialize(buffered_program, 32, 32, error)) {
                CHECK(observe_project(
                    buffered_owner, observation(1, Event::Open), *buffered_values, error));
                CHECK(
                    render(buffered_owner, source, owner_target, WindowDrawMode::Owner, 1, error));
                CHECK(observe_project(
                    buffered_owner, observation(2, Event::Move), *buffered_values, error));
                CHECK(!buffered_scratch.diagnostic_solver_reset(buffered_owner, 2, error));
                CHECK(!buffered_scratch.diagnostic_solver_sample(
                    source.source, a_target.target, a, error, false));
            } else {
                CHECK(false);
            }
        }
    }
#endif

    void owned_update_tail(const std::string &wasm, SourceImage &source, TargetImage &target) {
        auto package = make_package(wasm);
        package.textures = {Texture{.name = "history", .ping_pong = true}};
        Pass update;
        update.name = "history";
        update.phase = Phase::Update;
        update.vertex = default_vertex();
        update.fragment = R"(
            uniform highp sampler2D previous;
            uniform highp sampler2D borrowed_source;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = 0.5 * (texture(previous, hypr_uv) + texture(borrowed_source, hypr_uv));
            }
        )";
        update.inputs = {
            Binding{"previous", Ref{ResourceKind::Texture, 0, Side::Read}},
            Binding{"borrowed_source", Ref{ResourceKind::Source, 0, Side::Single}},
        };
        update.outputs = {Ref{ResourceKind::Texture, 0, Side::Write}};
        update.clear = false;
        package.passes.insert(package.passes.begin() + 3, std::move(update));
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            uniform highp sampler2D history;
            layout(location = 0) out highp vec4 color;
            void main() { color = vertex_tint * texture(history, hypr_uv); }
        )";
        package.passes.back().inputs = {
            Binding{"history", Ref{ResourceKind::Texture, 0, Side::Read}},
        };
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "prepare owned update package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        if (!observe_project(instance, observation(1, Event::Open), *values, error)) return;
        const auto afterProject = instance.statistics().update_passes;
        source.set({200, 40, 20, 255});
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(instance.statistics().update_passes == afterProject + 1);
        CHECK(pixel_is(target.pixel(12, 16),
            {100, 20, 10, 128},
            "owner runs source-fed update before render"));

        const auto tick2 = observation(2, Event::Move);
        CHECK(observe_project(instance, tick2, *values, error));
        const auto afterSecondProject = instance.statistics().update_passes;
        source.set({20, 200, 60, 255});
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
        CHECK(instance.statistics().update_passes == afterSecondProject);
        CHECK(pixel_is(
            target.pixel(12, 16), {100, 20, 10, 128}, "replay does not consume staged update"));

        target.fill(OLD_PIXEL);
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(instance.statistics().update_passes == afterSecondProject);
        CHECK(
            pixel_is(target.pixel(8, 16), OLD_PIXEL, "stale owner leaves final target untouched"));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(instance.statistics().update_passes == afterSecondProject + 1);
        CHECK(pixel_is(
            target.pixel(12, 16), {60, 110, 35, 192}, "new owner commits next ping-pong color"));

        const auto tick3 = observation(3, Event::Move);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(instance.statistics().update_passes == afterSecondProject + 1);
        CHECK(pixel_is(target.pixel(12, 16),
            {60, 110, 35, 192},
            "duplicate owner redraws without advancing feedback"));
        CHECK(observe_project(instance, tick3, *values, error));
        const auto afterThirdProject = instance.statistics().update_passes;
        const auto validSourceTexture = source.source.texture;
        source.source.texture = target.target.texture;
        target.target.private_clip = Clip{0, 0, 16, 32};
        target.fill(OLD_PIXEL);
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 3, error));
        CHECK(error == "invalid or aliased borrowed shader texture/framebuffer");
        CHECK(instance.statistics().update_passes == afterThirdProject);
        CHECK(pixel_is(
            target.pixel(8, 16), OLD_PIXEL, "invalid borrowed source leaves target untouched"));
        source.source.texture = validSourceTexture;

        draw_probe::fail_next = true;
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 3, error));
        CHECK(!std::exchange(draw_probe::fail_next, false));
        CHECK(error.starts_with("executing native shader pass"));
        CHECK(instance.statistics().update_passes == afterThirdProject);
        CHECK(pixel_is(
            target.pixel(12, 16), OLD_PIXEL, "failed feedback leaves final target untouched"));
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        target.target.private_clip.reset();
        CHECK(!render(instance, source, target, WindowDrawMode::Replay, 2, error));
    }
    void owned_field_feedback(const std::string &wasm,
        const SourceImage &source,
        const TargetImage &target,
        hyprimate::compute::Backend backend) {
        auto package = make_field_feedback_package(wasm);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;

        EGLContext context = eglGetCurrentContext();
        const hyprimate::compute::GlResolver computeResolver{
            .resolve = compute_probe::resolve,
            .is_current = compute_probe::current,
            .owner = static_cast<void *>(&context),
        };
        Program program;
        std::string error;
        const bool prepared = program.initialize_window(
            std::move(package), *values, error, eglGetProcAddress, computeResolver, backend);
        if (!prepared) std::fprintf(stderr, "prepare lifecycle field package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;

        Instance instance, sibling;
        const int failuresBeforeInstances = g_failures;
        CHECK(instance.initialize(program, 32, 32, error));
        CHECK(sibling.initialize(program, 32, 32, error));
        if (g_failures != failuresBeforeInstances) return;
        const TargetImage siblingTarget(32, 32);
        CHECK(siblingTarget.valid);
        if (!siblingTarget.valid) return;

        const auto sameComputeTransfers = [](const hyprimate::compute::Statistics &a,
                                              const hyprimate::compute::Statistics &b) {
            return a.upload_bytes == b.upload_bytes && a.copy_bytes == b.copy_bytes &&
                   a.readback_bytes == b.readback_bytes;
        };
        const auto routeDispatches = [backend](const hyprimate::compute::Statistics &stats) {
            return backend == hyprimate::compute::Backend::Native ? stats.native_dispatches
                                                                  : stats.slibs_dispatches;
        };
        const auto otherDispatches = [backend](const hyprimate::compute::Statistics &stats) {
            return backend == hyprimate::compute::Backend::Native ? stats.slibs_dispatches
                                                                  : stats.native_dispatches;
        };
        const auto projectOnly = instance.compute_statistics();
        const auto bufferUploads = upload_probe::calls;
        CHECK(projectOnly.upload_bytes == 0 && projectOnly.copy_bytes == 0 &&
              projectOnly.readback_bytes == 0);

        // The guest's second Project disables stepping; its authorized owner
        // primes the field, which must render its zeroed value.
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(observe_project(instance, observation(2, Event::Move), *values, error));
        CHECK(sameComputeTransfers(projectOnly, instance.compute_statistics()));
        CHECK(upload_probe::calls == bufferUploads);
        const auto beforePrime = instance.compute_statistics();
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
        const auto primed = instance.compute_statistics();
        CHECK(routeDispatches(primed) == 0 && otherDispatches(primed) == 0);
        CHECK(sameComputeTransfers(beforePrime, primed));
        CHECK(upload_probe::calls == bufferUploads);
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 0, 0, 255},
            "a skipped owner presents the initially zeroed field"));

        // A live transform-feedback query is rejected before the staged kernel
        // can mutate its field or consume its exact owner receipt.
        CHECK(observe_project(instance, observation(3, Event::Move), *values, error));
        const auto beforeQuery = instance.compute_statistics();
        const auto beforeQueryUpdates = instance.statistics().update_passes;
        target.fill(OLD_PIXEL);
        GLuint feedback_query = 0;
        glGenQueries(1, &feedback_query);
        glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, feedback_query);
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 3, error));
        glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
        CHECK(glGetError() == GL_NO_ERROR);
        glDeleteQueries(1, &feedback_query);
        CHECK(sameComputeTransfers(beforeQuery, instance.compute_statistics()));
        CHECK(routeDispatches(instance.compute_statistics()) == routeDispatches(beforeQuery));
        CHECK(instance.statistics().update_passes == beforeQueryUpdates);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) &&
              instance.window_pose(WindowPoseSelection::Committed)->tick == 2);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) &&
              instance.window_pose(WindowPoseSelection::Staged)->tick == 3);
        CHECK(pixel_is(target.pixel(16, 16),
            OLD_PIXEL,
            "active feedback query rejects the owner before target mutation"));

        const auto beforeFirstStep = instance.compute_statistics();
        const auto callbacksBeforeFirstStep = compute_probe::dispatches;
        GLint prior_framebuffer = 0, prior_active_texture = 0, prior_texture = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prior_framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prior_active_texture);
        glActiveTexture(GL_TEXTURE3);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prior_texture);
        GLuint sentinel_texture = 0;
        glGenTextures(1, &sentinel_texture);
        glBindTexture(GL_TEXTURE_2D, sentinel_texture);
        glBindFramebuffer(GL_FRAMEBUFFER, siblingTarget.target.framebuffer);
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 3, error));
        GLint restored_framebuffer = 0, restored_active_texture = 0, restored_texture = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &restored_framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &restored_active_texture);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &restored_texture);
        CHECK(restored_framebuffer == static_cast<GLint>(siblingTarget.target.framebuffer));
        CHECK(restored_active_texture == GL_TEXTURE3);
        CHECK(restored_texture == static_cast<GLint>(sentinel_texture));
        const auto firstStep = instance.compute_statistics();
        CHECK(routeDispatches(firstStep) == routeDispatches(beforeFirstStep) + std::uint64_t{3});
        CHECK(otherDispatches(firstStep) == 0);
        CHECK(
            compute_probe::dispatches ==
            callbacksBeforeFirstStep + (backend == hyprimate::compute::Backend::Native ? 3U : 0U));
        CHECK(sameComputeTransfers(beforeFirstStep, firstStep));
        CHECK(upload_probe::calls == bufferUploads);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prior_framebuffer));
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prior_texture));
        glDeleteTextures(1, &sentinel_texture);
        glActiveTexture(static_cast<GLenum>(prior_active_texture));
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(pixel_is(target.pixel(16, 16),
            {3, 3, 0, 255},
            "three feedback iterations apply the guest-written integer"));

        // A pending newer Project cannot change replay's committed field image;
        // neither its wrong receipt nor a duplicate receipt advances feedback.
        CHECK(observe_project(instance, observation(4, Event::Move), *values, error));
        const auto afterNewProject = instance.compute_statistics();
        target.fill(OLD_PIXEL);
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 3, error));
        CHECK(routeDispatches(instance.compute_statistics()) == routeDispatches(afterNewProject));
        CHECK(pixel_is(
            target.pixel(16, 16), OLD_PIXEL, "wrong owner receipt leaves target untouched"));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 3, error));
        CHECK(routeDispatches(instance.compute_statistics()) == routeDispatches(afterNewProject));
        CHECK(pixel_is(target.pixel(16, 16),
            {3, 3, 0, 255},
            "replay pins the old committed field while a newer Project is pending"));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 4, error));
        const auto skippedAgain = instance.compute_statistics();
        CHECK(routeDispatches(skippedAgain) == routeDispatches(afterNewProject));
        CHECK(pixel_is(target.pixel(16, 16),
            {3, 3, 0, 255},
            "run_parameter false preserves the prior feedback value"));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 4, error));
        CHECK(routeDispatches(instance.compute_statistics()) == routeDispatches(skippedAgain));
        CHECK(pixel_is(target.pixel(16, 16),
            {3, 3, 0, 255},
            "duplicate owner receipt does not advance feedback"));

        CHECK(observe_project(instance, observation(5, Event::Move), *values, error));
        const auto callbacksBeforeSecondStep = compute_probe::dispatches;
        const auto beforeSecondStep = instance.compute_statistics();
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 5, error));
        const auto secondStep = instance.compute_statistics();
        CHECK(routeDispatches(secondStep) == routeDispatches(beforeSecondStep) + 3);
        CHECK(otherDispatches(secondStep) == 0);
        CHECK(sameComputeTransfers(projectOnly, secondStep));
        CHECK(
            compute_probe::dispatches ==
            callbacksBeforeSecondStep + (backend == hyprimate::compute::Backend::Native ? 3U : 0U));
        CHECK(upload_probe::calls == bufferUploads);
        CHECK(pixel_is(target.pixel(16, 16),
            {12, 12, 0, 255},
            "an odd three-iteration update continues the prior integer feedback"));
        CHECK(render(instance, source, target, WindowDrawMode::Owner, 5, error));
        CHECK(routeDispatches(instance.compute_statistics()) == routeDispatches(secondStep));
        CHECK(pixel_is(target.pixel(16, 16),
            {12, 12, 0, 255},
            "duplicate live owner does not advance feedback"));

        // The sibling starts from its own zeroed field and cannot mutate this
        // instance's committed value.
        CHECK(observe_project(sibling, observation(1, Event::Open), *values, error));
        CHECK(observe_project(sibling, observation(2, Event::Move), *values, error));
        const auto siblingBefore = sibling.compute_statistics();
        siblingTarget.fill(OLD_PIXEL);
        CHECK(render(sibling, source, siblingTarget, WindowDrawMode::Owner, 2, error));
        CHECK(routeDispatches(sibling.compute_statistics()) == routeDispatches(siblingBefore));
        CHECK(pixel_is(
            siblingTarget.pixel(16, 16), {0, 0, 0, 255}, "sibling field is independently zeroed"));
        CHECK(observe_project(sibling, observation(3, Event::Move), *values, error));
        CHECK(render(sibling, source, siblingTarget, WindowDrawMode::Owner, 3, error));
        CHECK(pixel_is(
            siblingTarget.pixel(16, 16), {3, 3, 0, 255}, "sibling advances its own feedback"));
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, 5, error));
        CHECK(pixel_is(target.pixel(16, 16),
            {12, 12, 0, 255},
            "sibling dispatch leaves the primary field unchanged"));
        CHECK(sameComputeTransfers(projectOnly, instance.compute_statistics()));
        CHECK(sameComputeTransfers(siblingBefore, sibling.compute_statistics()));
        CHECK(upload_probe::calls == bufferUploads);

        // Inject a genuine GL_INVALID_VALUE through the private resolver path.
        // Native dispatch must fail before publishing a receipt or drawing.
        if (backend == hyprimate::compute::Backend::Native) {
            Instance failed;
            const TargetImage failedTarget(32, 32);
            CHECK(failed.initialize(program, 32, 32, error));
            CHECK(failedTarget.valid);
            CHECK(observe_project(failed, observation(1, Event::Open), *values, error));
            CHECK(observe_project(failed, observation(2, Event::Move), *values, error));
            CHECK(render(failed, source, failedTarget, WindowDrawMode::Owner, 2, error));
            const auto *committed_before_fault = failed.window_pose(WindowPoseSelection::Committed);
            CHECK(committed_before_fault && committed_before_fault->tick == 2);
            CHECK(observe_project(failed, observation(3, Event::Move), *values, error));
            const auto beforeFailedStep = failed.compute_statistics();
            const auto oldDispatchCalls = compute_probe::dispatches;
            failedTarget.fill(OLD_PIXEL);
            compute_probe::fail_next_dispatch = true;
            CHECK(!render(failed, source, failedTarget, WindowDrawMode::Owner, 3, error));
            CHECK(!compute_probe::fail_next_dispatch);
            CHECK(compute_probe::dispatches == oldDispatchCalls + 1);
            CHECK(error.find("GLES error") != std::string::npos);
            CHECK(sameComputeTransfers(beforeFailedStep, failed.compute_statistics()));
            CHECK(glGetError() == GL_NO_ERROR);
            CHECK(
                routeDispatches(failed.compute_statistics()) == routeDispatches(beforeFailedStep));
            CHECK(failed.window_pose(WindowPoseSelection::Committed) == nullptr);
            CHECK(pixel_is(failedTarget.pixel(16, 16),
                OLD_PIXEL,
                "failed native Update leaves its publication target untouched"));
            CHECK(!render(failed, source, failedTarget, WindowDrawMode::Replay, 2, error));
            CHECK(pixel_is(failedTarget.pixel(16, 16),
                OLD_PIXEL,
                "failed Update publishes no replayable receipt"));
        }
    }

    void independent_rounding(const std::string &wasm, const SourceImage &image) {
        auto package = make_package(wasm);
        package.blur_mask = true;
        package.window_lifecycle->blur_source = WindowBlurSource::Shape;
        package.passes.back().vertex = R"(
            layout(location = 0) in highp vec2 position;
            layout(location = 1) in highp vec4 vertex_color;
            out highp vec2 hypr_uv;
            out highp vec4 vertex_tint;
            void main() {
                // The guest's Open and Move poses have x offsets -0.5 and 0.
                hypr_uv = vec2((position.x + (hypr_event == 0 ? 0.9 : 0.4)) / 0.8,
                               (position.y + 0.6) / 1.2);
                vertex_tint = vertex_color;
                gl_Position = vec4(hypr_uv * 2.0 - 1.0, 0.0, 1.0);
            }
        )";
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vertex_tint * vec4(hypr_window_rounding_coverage(hypr_uv),
                             hypr_window_rounding / 32.0, hypr_blur_mask ? 1.0 : 0.0, 1.0);
            }
        )";
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        if (!observe_project(instance, observation(1, Event::Open), *values, error)) return;
        TargetImage color(32, 32), matte(32, 32);
        const SourceImage shape;
        const WindowMatteTarget pair{matte.target.framebuffer, matte.target.texture, &shape.source};
        const auto coverage = [](int x, int y, float radius) {
            if (radius <= 0) return 1.F;
            const float px = std::abs(x + 0.5F - 16.F) - (16.F - radius) + 1.F / 32.F;
            const float py = std::abs(y + 0.5F - 16.F) - (16.F - radius) + 1.F / 32.F;
            if (px + py <= radius) return 1.F;
            constexpr float smoothing = 3.14159265F / 5.34665793F;
            const float t = std::clamp(
                (std::sqrt(px * px + py * py) - radius + smoothing) / (2.F * smoothing), 0.F, 1.F);
            return 1.F - t * t * (3.F - 2.F * t);
        };
        const std::array<hyprimate::CornerRadii, 3> cases{
            {{0, 4, 8, 12}, {0, 0, 0, 0}, {8, 8, 8, 8}}};
        for (std::size_t c = 0; c < cases.size(); ++c) {
            color.target.window_rounding = cases[c];
            const auto mode = c == 0 ? WindowDrawMode::Owner : WindowDrawMode::Replay;
            CHECK(instance.render_window_pair(image.source, color.target, mode, 1, &pair, error));
            const float radii[] = {
                cases[c].top_left, cases[c].top_right, cases[c].bottom_right, cases[c].bottom_left};
            for (int corner = 0; corner < 4; ++corner) {
                for (const int offset : {1, 3, 5, 8}) {
                    const int x = (corner == 1 || corner == 2) ? 31 - offset : offset;
                    const int y = corner >= 2 ? 31 - offset : offset;
                    const auto red = static_cast<std::uint8_t>(
                        std::lround(coverage(x, y, radii[corner]) * 255.F));
                    const auto green =
                        static_cast<std::uint8_t>(std::lround(cases[c].max() * 255.F / 32.F));
                    CHECK(
                        pixel_is(color.pixel(x, y), {red, green, 0, 255}, "color corner coverage"));
                    CHECK(pixel_is(
                        matte.pixel(x, y), {red, green, 255, 255}, "blur corner coverage"));
                }
            }
        }
        auto scaled = observation(2, Event::Move);
        scaled.scale = 2.0;
        if (!observe_project(instance, scaled, *values, error)) return;
        color.target.window_rounding = cases[0] * 2.0;
        CHECK(instance.render_window_pair(
            image.source, color.target, WindowDrawMode::Owner, 2, &pair, error));
        const float scaledRadii[] = {0, 8, 16, 24};
        for (int corner = 0; corner < 4; ++corner) {
            const int x = (corner == 1 || corner == 2) ? 28 : 3;
            const int y = corner >= 2 ? 28 : 3;
            const auto red =
                static_cast<std::uint8_t>(std::lround(coverage(x, y, scaledRadii[corner]) * 255.F));
            CHECK(pixel_is(color.pixel(x, y), {red, 191, 0, 255}, "scaled color corner"));
            CHECK(pixel_is(matte.pixel(x, y), {red, 191, 255, 255}, "scaled blur corner"));
        }
        for (int corner = 0; corner < 4; ++corner) {
            for (const float invalid : {-1.F,
                     std::numeric_limits<float>::infinity(),
                     std::numeric_limits<float>::quiet_NaN()}) {
                color.target.window_rounding = {};
                auto &r = color.target.window_rounding;
                if (corner == 0)
                    r.top_left = invalid;
                else if (corner == 1)
                    r.top_right = invalid;
                else if (corner == 2)
                    r.bottom_right = invalid;
                else
                    r.bottom_left = invalid;
                CHECK(!instance.render_window(
                    image.source, color.target, WindowDrawMode::Replay, 2, error));
            }
        }
    }

    void lower_scene_input(const std::string &wasm, SourceImage &image, const TargetImage &target) {
        auto package = make_package(wasm);
        package.blur_mask = true;
        package.window_lifecycle->blur_source = WindowBlurSource::Shape;
        package.window_lifecycle->close_blur = WindowCloseBlur::Posed;
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = vertex_tint * (hypr_lower_scene_available
                    ? texture(hypr_lower_scene, hypr_lower_scene_uv.xy + hypr_uv * hypr_lower_scene_uv.zw)
                    : vec4(0.0, 0.0, 1.0, 1.0));
            }
        )";
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        // The guest's first pose spans NDC x=[-0.9,-0.1], so sample inside it.
        if (!observe_project(instance, observation(1, Event::Open), *values, error)) return;
        CHECK(render(instance, image, target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(
            target.pixel(8, 16), {0, 0, 255, 255}, "absent lower scene remains unavailable"));
        const TargetImage crop(2, 1);
        const std::array<Pixel, 2> pixels{{{255, 0, 0, 255}, {0, 255, 0, 255}}};
        glBindTexture(GL_TEXTURE_2D, crop.target.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        image.source.lower_scene = crop.target.texture;
        image.source.lower_scene_uv = {0, 0, 0.1F, 1};
        CHECK(render(instance, image, target, WindowDrawMode::Replay, 1, error));
        CHECK(
            pixel_is(target.pixel(8, 16), {255, 0, 0, 255}, "authorized crop reaches color draw"));
        image.source.lower_scene_uv = {0.9F, 0, 0.1F, 1};
        CHECK(render(instance, image, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            target.pixel(8, 16), {0, 255, 0, 255}, "crop UV maps window to selected pixels"));
        const SourceImage shape;
        const TargetImage matte(32, 32);
        const WindowMatteTarget pair{matte.target.framebuffer, matte.target.texture, &shape.source};
        CHECK(instance.render_window_pair(
            image.source, target.target, WindowDrawMode::Replay, 1, &pair, error));
        CHECK(pixel_is(
            target.pixel(8, 16), {0, 255, 0, 255}, "color retains lower scene in paired draw"));
        CHECK(pixel_is(matte.pixel(8, 16), {0, 0, 255, 255}, "matte cannot sample lower scene"));
        image.source.lower_scene_uv = {-0.1F, 0, 1, 1};
        CHECK(!render(instance, image, target, WindowDrawMode::Replay, 1, error));
        image.source.lower_scene_uv = {0, 0, 1, 1};
        image.source.lower_scene = image.source.texture;
        CHECK(!render(instance, image, target, WindowDrawMode::Replay, 1, error));
        image.source.lower_scene = target.target.texture;
        CHECK(!render(instance, image, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(target.pixel(8, 16), {0, 255, 0, 255}, "aliased crop cannot alter target"));
        image.source.lower_scene = 0;
        image.source.lower_scene_uv = {0, 0, 1, 1};
        CHECK(render(instance, image, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(target.pixel(8, 16), {0, 0, 255, 255}, "revoked crop is not retained"));
    }

    void snapshot_affine(const std::string &wasm, SourceImage &image, TargetImage &target) {
        const Pixel original{255, 255, 255, 255};
        const auto runVariant = [&](bool named_source, bool lowp_sampler = true) {
            auto package = make_package(wasm);
            if (named_source) {
                package.passes.back().inputs.push_back(
                    {"u_window", {ResourceKind::Source, 0, Side::Single}});
                package.passes.back().fragment =
                    (lowp_sampler ? "uniform lowp sampler2D u_window;\n"
                                  : "uniform sampler2D u_window;\n") +
                    std::string{R"(
                    in highp vec4 vertex_tint;
                    layout(location = 0) out highp vec4 color;
                    void main() {
                        color = vertex_tint * hypr_sample_source(u_window, vec2(hypr_uv.x, 0.5));
                    }
                )"};
            } else {
                package.passes.back().fragment = R"(
                    in highp vec4 vertex_tint;
                    layout(location = 0) out highp vec4 color;
                    void main() {
                        color = vertex_tint * hypr_sample_source(vec2(hypr_uv.x, 0.5));
                    }
                )";
            }
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) return;
            Program program;
            std::string error;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            CHECK(prepared);
            if (!prepared) {
                std::fprintf(stderr, "%s\n", error.c_str());
                return;
            }
            Instance instance;
            const bool ready = instance.initialize(program, 32, 32, error);
            CHECK(ready);
            if (!ready || !observe_project(instance, observation(1, Event::Open), *values, error))
                return;
            image.set(original);
            image.source.snapshot_sampling = IsolatedSnapshotSampling{
                .backing_size = {8, 8}, .crop_origin = {0, 3}, .presentation = {-2, 3, 8, 1}};
            CHECK(render(instance, image, target, WindowDrawMode::Owner, 1, error));
            CHECK(pixel_is(target.pixel(5, 16), original, "clamp to backing edge first"));
            CHECK(pixel_is(target.pixel(10, 16),
                {223, 223, 223, 223},
                "bilinear tap outside isolated crop is transparent"));
            CHECK(pixel_is(
                target.pixel(14, 16), {0, 0, 0, 0}, "outside isolated crop is not its edge color"));
            image.source.snapshot_sampling->crop_origin[0] = 8;
            CHECK(!render(instance, image, target, WindowDrawMode::Replay, 1, error));
            CHECK(pixel_is(
                target.pixel(10, 16), {223, 223, 223, 223}, "invalid crop leaves target intact"));
            image.set({0, 255, 0, 255});
            image.source.snapshot_sampling = IsolatedSnapshotSampling{
                .backing_size = {8, 8}, .crop_origin = {0, 4}, .presentation = {-2, 4, 8, 1}};
            CHECK(render(instance, image, target, WindowDrawMode::Replay, 1, error));
            CHECK(pixel_is(target.pixel(5, 16),
                {0, 255, 0, 255},
                "updated snapshot crop and source UV sample the newly authorized color"));
            CHECK(pixel_is(target.pixel(10, 16),
                {0, 223, 0, 223},
                "updated crop keeps outside bilinear taps transparent"));
            image.source.snapshot_sampling =
                IsolatedSnapshotSampling{.backing_size = {static_cast<GLint>(image.source.width),
                                             static_cast<GLint>(image.source.height)},
                    .crop_origin = {0, 0},
                    .presentation = {0,
                        0,
                        static_cast<float>(image.source.width),
                        static_cast<float>(image.source.height)}};
            CHECK(render(instance, image, target, WindowDrawMode::Replay, 1, error));
            image.source.snapshot_sampling->backing_size[0]--;
            CHECK(!render(instance, image, target, WindowDrawMode::Replay, 1, error));
            image.source.snapshot_sampling.reset();
            image.set(original);
        };
        runVariant(false);
        runVariant(true);
        runVariant(true, false);
    }

    bool open_worker_host_drive(const std::string &wasm) {
        auto package = make_worker_package(wasm);
        package.events = {Event::Open};
        package.window_lifecycle->motion_trigger = WindowMotionTrigger::Selected;
        package.window_lifecycle->drive_body = true;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return false;
        std::string error;
        Program program;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        CHECK(prepared);
        if (!prepared) return false;
        const auto pool = make_window_worker_pool();
        CHECK(pool != nullptr);
        if (!pool) return false;

        auto entry = observation(1, Event::Open);
        entry.flags |= HyprimateWindowOpenEnabled;
        entry.delta_s = 0.04;  // Nine full publication slices and one remainder.
        entry.body[0] = entry.capture[0] = -8;
        auto project = entry;
        project.phase = HyprimateWindowProject;
        project.delta_s = 0;
        std::copy(std::begin(entry.goal_body), std::end(entry.goal_body), std::begin(project.body));
        std::copy(std::begin(entry.rest_capture),
            std::end(entry.rest_capture),
            std::begin(project.capture));
        auto frame = worker_frame(project);
        frame.event = Event::Open;

        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        HyprimateWindowStepResultV1 step{};
        CHECK(instance.observe_window(entry, *values, step, error));
        CHECK(step.status == HyprimateWindowDraw && step.action == HyprimateWindowDrive);
        CHECK(std::equal(std::begin(step.body), std::end(step.body), std::begin(entry.goal_body)));
        CHECK(
            instance.project_worker_window(project, frame, error) == WindowProjectStatus::Awaiting);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(instance.authorize_worker_window(1, *pool, error));
        CHECK(!instance.authorize_worker_window(1, *pool, error));
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
        auto next = project;
        next.tick = 2;
        next.phase = HyprimateWindowObserve;
        next.flags &= ~HyprimateWindowEventEntry;
        next.delta_s = 0.04;
        CHECK(instance.observe_window(next, *values, step, error));
        auto next_frame = worker_frame(next);
        next_frame.event = Event::Open;
        next.phase = HyprimateWindowProject;
        next.delta_s = 0;
        CHECK(
            instance.project_worker_window(next, next_frame, error) == WindowProjectStatus::Staged);
        CHECK(instance.window_worker_serial(true) == 2);
        CHECK(instance.authorize_worker_window(2, *pool, error));
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        next.tick = 3;
        next.phase = HyprimateWindowObserve;
        CHECK(instance.observe_window(next, *values, step, error));
        next_frame.tick = 3;
        next.phase = HyprimateWindowProject;
        CHECK(
            instance.project_worker_window(next, next_frame, error) == WindowProjectStatus::Staged);
        CHECK(instance.window_worker_serial(true) == 12);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) &&
              instance.window_pose(WindowPoseSelection::Staged)->pose.progress == 1);
        CHECK(instance.authorize_worker_window(3, *pool, error));

        // Fill the bounded lane faster than it can consume 1/240s slices. The
        // compositor must retain unsent slices and cap newly observed time,
        // not fault or publish a native duplicate when the queue is full.
        for (std::uint64_t tick = 4; tick <= 12; ++tick) {
            next.tick = tick;
            next.phase = HyprimateWindowObserve;
            next.delta_s = 0.05;
            CHECK(instance.observe_window(next, *values, step, error));
            next_frame.tick = tick;
            next.phase = HyprimateWindowProject;
            next.delta_s = 0;
            CHECK(instance.project_worker_window(next, next_frame, error) !=
                  WindowProjectStatus::Error);
            CHECK(instance.authorize_worker_window(tick, *pool, error));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
        next.tick = 13;
        next.phase = HyprimateWindowObserve;
        next.delta_s = 0;
        CHECK(instance.observe_window(next, *values, step, error));
        next_frame.tick = 13;
        next.phase = HyprimateWindowProject;
        CHECK(
            instance.project_worker_window(next, next_frame, error) == WindowProjectStatus::Staged);
        CHECK(instance.window_worker_serial(true) > 12);
        CHECK(instance.authorize_worker_window(13, *pool, error));

        Instance denied;
        CHECK(denied.initialize(program, 32, 32, error));
        CHECK(denied.observe_window(entry, *values, step, error));
        auto wrong_project = project;
        wrong_project.body[0] -= 1;
        CHECK(denied.project_worker_window(wrong_project, frame, error) ==
              WindowProjectStatus::Error);
        CHECK(!denied.authorize_worker_window(1, *pool, error));
        CHECK(denied.window_pose(WindowPoseSelection::Committed) == nullptr);
        Instance timed_out;
        CHECK(timed_out.initialize(program, 32, 32, error));
        auto overdue = entry;
        overdue.event_elapsed_s = overdue.requested_duration_s * 4 + 0.001;
        CHECK(timed_out.observe_window(overdue, *values, step, error));
        auto overdue_project = overdue;
        overdue_project.phase = HyprimateWindowProject;
        overdue_project.delta_s = 0;
        std::copy(std::begin(overdue.goal_body),
            std::end(overdue.goal_body),
            std::begin(overdue_project.body));
        std::copy(std::begin(overdue.rest_capture),
            std::end(overdue.rest_capture),
            std::begin(overdue_project.capture));
        auto overdue_frame = worker_frame(overdue_project);
        overdue_frame.event = Event::Open;
        CHECK(timed_out.project_worker_window(overdue_project, overdue_frame, error) ==
              WindowProjectStatus::Complete);
        CHECK(timed_out.statistics().worker_stretch_timeouts == 1);
        CHECK(timed_out.window_pose(WindowPoseSelection::Committed) == nullptr);

        Instance at_goal;
        CHECK(at_goal.initialize(program, 32, 32, error));
        auto settled = entry;
        std::copy(
            std::begin(settled.goal_body), std::end(settled.goal_body), std::begin(settled.body));
        CHECK(at_goal.observe_window(settled, *values, step, error));
        CHECK(step.status == HyprimateWindowDraw && step.action == HyprimateWindowActionNone);

        Instance not_entry;
        CHECK(not_entry.initialize(program, 32, 32, error));
        entry.flags &= ~HyprimateWindowEventEntry;
        CHECK(not_entry.observe_window(entry, *values, step, error));
        CHECK(step.status == HyprimateWindowDraw && step.action == HyprimateWindowActionNone);
        return g_failures == 0;
    }

    void open_worker_preparation_backpressure(const std::string &wasm) {
        auto package = make_worker_package(wasm);
        package.events = {Event::Open};
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program program;
        CHECK(program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        for (const bool fullRing : {false, true}) {
            auto pool = std::make_shared<hyprimate::wasm::WindowWorkerPool>(1);
            Instance instance;
            CHECK(instance.initialize(program, 32, 32, error));
            auto input = observation(1, Event::Open, fullRing ? 0x12340002ULL : 0x12340001ULL);
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.flags |= HyprimateWindowOpenEnabled;
            auto frame = worker_frame(input);
            frame.event = Event::Open;
            const auto submit = [&](std::uint64_t tick, double delta) {
                input.tick = tick;
                input.flags &= ~HyprimateWindowEventEntry;
                if (tick == 1) input.flags |= HyprimateWindowEventEntry;
                input.phase = HyprimateWindowObserve;
                input.delta_s = delta;
                HyprimateWindowStepResultV1 step{};
                if (!instance.observe_window(input, *values, step, error)) {
                    CHECK(false);
                    return WindowProjectStatus::Error;
                }
                frame.tick = tick;
                input.phase = HyprimateWindowProject;
                input.delta_s = 0;
                const auto status = instance.project_worker_window(input, frame, error);
                CHECK(status != WindowProjectStatus::Error);
                if (status != WindowProjectStatus::Error)
                    CHECK(instance.authorize_worker_window(tick, *pool, error));
                return status;
            };
            const auto last = fullRing ? 40U : 5U;
            for (std::uint64_t tick = 1; tick <= last; ++tick)
                submit(tick, fullRing ? 0 : tick == 1 ? 0.02 : 0.04);
            bool ready = false;
            for (std::uint64_t tick = last + 1; tick < last + 150 && !ready; ++tick) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
                const auto status = submit(tick, 0);
                if (status == WindowProjectStatus::Error) break;
                if (status == WindowProjectStatus::Staged) {
                    const auto *pose = instance.window_pose(WindowPoseSelection::Staged);
                    // select() returns the newest published pose, so a poll delayed
                    // past later lane publications skips the first visible receipt.
                    // The invariant is that no pose is visible before preparation
                    // completes: tick 2 with offered advance, tick 32 at delta 0.
                    CHECK(pose && pose->frame.tick >= (fullRing ? 32U : 2U) &&
                          pose->frame.tick <= tick);
                    ready = true;
                }
            }
            CHECK(ready);
        }
    }

    void v3_open_skips_nondrawable_publications(const std::string &wasm) {
        auto package = make_indexed_worker_package(wasm);
        package.events = {Event::Open, Event::Close};
        package.window_lifecycle->worker_version = 3;
        package.window_lifecycle->continue_open_to_close = true;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "Open regression package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return;
        Instance instance;
        const SourceImage source;
        const TargetImage target(32, 32);
        hyprimate::wasm::WindowWorkerPool pool(1, {.start_spacing = std::chrono::microseconds{1}});
        const bool initialized = instance.initialize(program, 32, 32, error);
        if (!target.valid || !initialized)
            std::fprintf(stderr, "Open regression instance: %s\n", error.c_str());
        CHECK(target.valid && initialized);
        if (!target.valid || !initialized) return;
        target.fill(OLD_PIXEL);
        auto input = observation(1, Event::Open, 0x12340003ULL);
        input.flags |= HyprimateWindowOpenEnabled;
        input.event_elapsed_s = 0;
        input.sample_s = 0;
        for (std::uint64_t tick = 1; tick <= 80; ++tick) {
            input.tick = tick;
            input.phase = HyprimateWindowObserve;
            if (tick > 1) input.flags &= ~HyprimateWindowEventEntry;
            input.delta_s = 1.0 / 60.0;
            if (!observe_only(instance, input, *values, error)) return;
            auto frame = worker_frame(input);
            frame.event = Event::Open;
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            if (status != WindowProjectStatus::Awaiting && status != WindowProjectStatus::Staged) {
                std::fprintf(stderr,
                    "open project tick %llu: %s\n",
                    static_cast<unsigned long long>(tick),
                    error.c_str());
                CHECK(false);
                return;
            }
            CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
            CHECK(instance.window_worker_serial(false) == 0);
            if (!instance.authorize_worker_window(tick, pool, error)) {
                std::fprintf(stderr,
                    "open authorize tick %llu: %s\n",
                    static_cast<unsigned long long>(tick),
                    error.c_str());
                CHECK(false);
                return;
            }
            if (status == WindowProjectStatus::Awaiting) {
                CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
                continue;
            }
            const auto staged_serial = instance.window_worker_serial(true);
            // This fixture becomes ready during the third 24-job preparation batch.
            // The next batch previews its first advance, not its catch-up tail.
            CHECK(staged_serial == 1 + 3 * 24 + 1);
            CHECK(pixel_is(target.pixel(16, 16), OLD_PIXEL, "open staged target untouched"));
            CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
            CHECK(instance.window_worker_serial(false) == staged_serial);
            CHECK(pixel_is(target.pixel(16, 16), {255, 255, 255, 255}, "open center raster"));
            return;
        }
        std::fprintf(stderr, "Open did not produce a drawable pose after preparation\n");
        CHECK(false);
    }

    bool worker_lifecycle(const std::string &wasm, hyprimate::compute::Backend backend) {
        (void)backend;
        auto package = make_worker_package(wasm);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return false;
        std::string error;
        Program program;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared)
            std::fprintf(stderr, "prepare worker lifecycle package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return false;

        const SourceImage source;
        const TargetImage target(32, 32);
        const TargetImage faultTarget(32, 32);
        CHECK(target.valid && faultTarget.valid);
        if (!target.valid || !faultTarget.valid) return false;
        const auto pool = make_window_worker_pool();
        CHECK(pool != nullptr);
        if (!pool) return false;

        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        if (g_failures) return false;
        target.fill(OLD_PIXEL);
        const auto uploadsBefore = upload_probe::calls;
        const auto firstStatus = project_worker(instance, worker_observation(1), *values, error);
        CHECK(firstStatus == WindowProjectStatus::Awaiting);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(upload_probe::calls == uploadsBefore);
        HyprimateWindowStepResultV1 duplicate_step{};
        const auto duplicateObservation = worker_observation(1);
        CHECK(!instance.observe_window(duplicateObservation, *values, duplicate_step, error));
        CHECK(!instance.observe_window(worker_observation(0), *values, duplicate_step, error));
        auto duplicate_projection = duplicateObservation;
        duplicate_projection.phase = HyprimateWindowProject;
        duplicate_projection.delta_s = 0;
        CHECK(instance.project_worker_window(duplicate_projection,
                  worker_frame(duplicateObservation),
                  error) == WindowProjectStatus::Error);
        CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
        CHECK(instance.authorize_worker_window(1, *pool, error));
        CHECK(!instance.authorize_worker_window(1, *pool, error));
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(pixel_is(
            target.pixel(16, 16), OLD_PIXEL, "Awaiting keeps native fallback target intact"));
        std::this_thread::sleep_for(std::chrono::milliseconds{3});

        // Wrong authorization is a separate instance: it must fail closed without
        // making the correctly staged tick drawable.
        Instance stale;
        CHECK(stale.initialize(program, 32, 32, error));
        if (!g_failures) {
            CHECK(project_worker(stale, worker_observation(1), *values, error) ==
                  WindowProjectStatus::Awaiting);
            CHECK(!stale.authorize_worker_window(2, *pool, error));
            CHECK(error == "stale worker authorization");
            CHECK(stale.window_pose(WindowPoseSelection::Committed) == nullptr);
        }

        // Resize, workspace shift and bypass are not worker-compatible inputs.
        for (unsigned invalid = 0; invalid < 3; ++invalid) {
            Instance rejected;
            CHECK(rejected.initialize(program, 32, 32, error));
            auto input = worker_observation(1);
            if (invalid == 0) input.motion_flags |= HyprimateWindowResized;
            if (invalid == 1) input.motion_flags |= HyprimateWindowWorkspaceShifted;
            if (invalid == 2) input.flags |= HyprimateWindowWorkspaceBypass;
            HyprimateWindowStepResultV1 result{};
            CHECK(!rejected.observe_window(input, *values, result, error));
            CHECK(rejected.window_pose(WindowPoseSelection::Staged) == nullptr);
            CHECK(rejected.window_pose(WindowPoseSelection::Committed) == nullptr);
        }

        bool missed_owner = false;
        float missed_progress = -1.F;
        bool missed_hold_checked = false;
        bool saw_committed = false;
        bool completed = false;
        std::uint64_t authorized_tick = 1;
        // Pace ticks to lane latency so queued advance credit cannot exhaust
        // before the lane publishes; the fixed project limit bounds total wait.
        for (std::uint64_t tick = 2; tick <= 64 && !completed; ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds{16});
            const auto status = project_worker(instance, worker_observation(tick), *values, error);
            CHECK(status != WindowProjectStatus::Error);
            if (missed_owner && !missed_hold_checked) CHECK(status == WindowProjectStatus::Staged);
            if (status == WindowProjectStatus::Complete) {
                CHECK(tick > authorized_tick);
                CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
                const auto beforeCompleteReplay = upload_probe::calls;
                const auto committedPixel = target.pixel(12, 16);
                CHECK(!render(
                    instance, source, target, WindowDrawMode::Replay, authorized_tick, error));
                CHECK(upload_probe::calls == beforeCompleteReplay);
                CHECK(pixel_is(target.pixel(12, 16),
                    committedPixel,
                    "consumed COMPLETE rejects raw replay without changing output"));
                completed = true;
                break;
            }
            if (status == WindowProjectStatus::Staged) {
                const auto staged = instance.window_pose(WindowPoseSelection::Staged);
                CHECK(staged && staged->tick == tick);
                CHECK(staged && staged->frame.tick < tick);
                CHECK(staged && std::abs(staged->frame.elapsed -
                                         static_cast<float>(staged->frame.tick) / 60.F) < 0.0001F);
                CHECK(staged && staged->frame.delta == 1.F / 60.F);
                CHECK(staged && staged->frame.duration == 0.25F);
                CHECK(staged && staged->frame.event == Event::Move);
                CHECK(staged && staged->pose.progress == 0.375F);
                CHECK(staged && staged->pose.progress > 0.F && staged->pose.progress <= 1.F);

                target.fill(OLD_PIXEL);
                const auto beforeUnauthorized = upload_probe::calls;
                CHECK(!render(instance, source, target, WindowDrawMode::Owner, tick, error));
                CHECK(upload_probe::calls == beforeUnauthorized);
                CHECK(pixel_is(target.pixel(16, 16),
                    OLD_PIXEL,
                    "staged worker result cannot draw before exact authorization"));
                HyprimateWindowStepResultV1 repeated_step{};
                auto repeated_observation = worker_observation(tick);
                CHECK(
                    !instance.observe_window(repeated_observation, *values, repeated_step, error));
                repeated_observation.phase = HyprimateWindowProject;
                repeated_observation.delta_s = 0;
                CHECK(instance.project_worker_window(repeated_observation,
                          worker_frame(worker_observation(tick)),
                          error) == WindowProjectStatus::Error);
                const auto retainedStage = instance.window_pose(WindowPoseSelection::Staged);
                CHECK(retainedStage && staged && retainedStage->tick == staged->tick &&
                      retainedStage->pose.progress == staged->pose.progress);
                CHECK(upload_probe::calls == beforeUnauthorized);
                CHECK(pixel_is(target.pixel(16, 16),
                    OLD_PIXEL,
                    "duplicate raw requests preserve staged output and target"));

                if (!missed_owner) {
                    missed_owner = true;
                    missed_progress = staged ? staged->pose.progress : -1.F;
                    continue;
                }
                missed_hold_checked = true;
                CHECK(staged && staged->pose.progress == missed_progress);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                authorized_tick = tick;
                const auto beforeOwner = upload_probe::calls;
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                CHECK(upload_probe::calls == beforeOwner + 2);
                const auto committed = instance.window_pose(WindowPoseSelection::Committed);
                CHECK(committed && committed->tick == tick);
                CHECK(committed && committed->frame.tick < tick);
                CHECK(pixel_is(target.pixel(12, 16),
                    {255, 0, 0, 255},
                    "authorized worker pose and graphics buffers commit together"));
                const auto beforeReplay = upload_probe::calls;
                CHECK(render(instance, source, target, WindowDrawMode::Replay, tick, error));
                CHECK(upload_probe::calls == beforeReplay);
                CHECK(pixel_is(target.pixel(12, 16),
                    {255, 0, 0, 255},
                    "worker replay preserves committed pixels without reupload"));
                saw_committed = true;
            } else {
                CHECK(status == WindowProjectStatus::Awaiting ||
                      status == WindowProjectStatus::Committed);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                authorized_tick = tick;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{3});
        }
        CHECK(missed_owner);
        CHECK(saw_committed);
        CHECK(completed);
        CHECK(missed_hold_checked);

        // A staged upload failure must not publish a partial worker commit.
        Instance fault;
        CHECK(fault.initialize(program, 32, 32, error));
        if (g_failures) return false;
        faultTarget.fill(OLD_PIXEL);
        auto status = project_worker(fault, worker_observation(1), *values, error);
        CHECK(status == WindowProjectStatus::Awaiting);
        CHECK(fault.authorize_worker_window(1, *pool, error));
        bool found_fault_stage = false;
        for (std::uint64_t tick = 2; tick <= 64 && !found_fault_stage; ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds{16});
            status = project_worker(fault, worker_observation(tick), *values, error);
            if (status == WindowProjectStatus::Complete || status == WindowProjectStatus::Error)
                break;
            if (status == WindowProjectStatus::Staged) {
                CHECK(fault.authorize_worker_window(tick, *pool, error));
                upload_probe::armed_calls = 0;
                upload_probe::fail_second = true;
                CHECK(!render(fault, source, faultTarget, WindowDrawMode::Owner, tick, error));
                CHECK(!upload_probe::fail_second);
                CHECK(upload_probe::armed_calls == 2);
                CHECK(fault.window_pose(WindowPoseSelection::Committed) == nullptr);
                CHECK(!render(fault, source, faultTarget, WindowDrawMode::Replay, tick, error));
                CHECK(pixel_is(faultTarget.pixel(16, 16),
                    OLD_PIXEL,
                    "failed worker upload leaves no committed graphics publication"));
                found_fault_stage = true;
            } else {
                CHECK(status == WindowProjectStatus::Awaiting ||
                      status == WindowProjectStatus::Committed);
                CHECK(fault.authorize_worker_window(tick, *pool, error));
            }
        }
        CHECK(found_fault_stage);
        Instance revoked;
        CHECK(revoked.initialize(program, 32, 32, error));
        const auto revokePool = make_window_worker_pool();
        CHECK(revokePool != nullptr);
        if (revokePool && !g_failures) {
            faultTarget.fill(OLD_PIXEL);
            CHECK(project_worker(revoked, worker_observation(1), *values, error) ==
                  WindowProjectStatus::Awaiting);
            CHECK(revoked.authorize_worker_window(1, *revokePool, error));
            std::uint64_t committed_tick = 0;
            bool revoked_owner_checked = false;
            for (std::uint64_t tick = 2; tick <= 64 && !revoked_owner_checked; ++tick) {
                std::this_thread::sleep_for(std::chrono::milliseconds{16});
                status = project_worker(revoked, worker_observation(tick), *values, error);
                if (status == WindowProjectStatus::Complete || status == WindowProjectStatus::Error)
                    break;
                if (status == WindowProjectStatus::Staged) {
                    CHECK(revoked.authorize_worker_window(tick, *revokePool, error));
                    if (!committed_tick) {
                        CHECK(render(
                            revoked, source, faultTarget, WindowDrawMode::Owner, tick, error));
                        committed_tick = tick;
                        continue;
                    }
                    revokePool->stop();
                    CHECK(revoked.window_pose(WindowPoseSelection::Staged) == nullptr);
                    CHECK(revoked.window_pose(WindowPoseSelection::Committed) == nullptr);
                    faultTarget.fill(OLD_PIXEL);
                    const auto beforeRevokedOwner = upload_probe::calls;
                    CHECK(
                        !render(revoked, source, faultTarget, WindowDrawMode::Owner, tick, error));
                    CHECK(upload_probe::calls == beforeRevokedOwner);
                    CHECK(pixel_is(faultTarget.pixel(16, 16),
                        OLD_PIXEL,
                        "revoked lease rejects owning stage without changing output"));
                    const auto beforeRevokedReplay = upload_probe::calls;
                    CHECK(!render(revoked,
                        source,
                        faultTarget,
                        WindowDrawMode::Replay,
                        committed_tick,
                        error));
                    CHECK(upload_probe::calls == beforeRevokedReplay);
                    CHECK(pixel_is(faultTarget.pixel(16, 16),
                        OLD_PIXEL,
                        "revoked lease rejects committed replay without changing output"));
                    revoked_owner_checked = true;
                } else {
                    CHECK(status == WindowProjectStatus::Awaiting ||
                          status == WindowProjectStatus::Committed);
                    CHECK(revoked.authorize_worker_window(tick, *revokePool, error));
                }
            }
            CHECK(committed_tick != 0);
            CHECK(revoked_owner_checked);
        }
        return g_failures == 0;
    }

    bool worker_indexed_streams(const std::string &wasm) {
        auto package = make_indexed_worker_package(wasm);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return false;
        std::string error;
        Program program;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "U16 worker preparation: %s\n", error.c_str());
        CHECK(prepared);
        if (g_failures) return false;

        SourceImage source;
        const TargetImage target(32, 32);
        CHECK(target.valid);
        if (!target.valid) return false;
        auto pool = make_window_worker_pool();
        CHECK(pool != nullptr);
        if (!pool) return false;

        // Two coincident triangles: the first packet ends opaque, while the next
        // packet ends with a transparent green fragment. With replacement
        // semantics the second packet must replace both RGB and alpha.
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        if (g_failures) return false;
        std::uint64_t tick = 1;
        CHECK(
            project_worker(instance, worker_observation(tick, INDEXED_U16_SEED), *values, error) ==
            WindowProjectStatus::Awaiting);
        CHECK(instance.authorize_worker_window(tick, *pool, error));
        CHECK(wait_for_worker_frame(instance, *values, error, INDEXED_U16_SEED, tick, 1));
        const auto firstStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(firstStage && firstStage->tick == tick && firstStage->frame.tick == 1);
        const auto beforeDeniedOwner = upload_probe::calls;
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforeDeniedOwner);
        CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(instance.authorize_worker_window(tick, *pool, error));
        const auto beforeFirstCommit = upload_probe::calls;
        const auto beforeFirstBytes = upload_probe::bytes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforeFirstCommit + 3);
        CHECK(upload_probe::bytes == beforeFirstBytes + 156);
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "U16 reversed triangles leave the opaque triangle last"));
        auto committed = instance.window_pose(WindowPoseSelection::Committed);
        CHECK(committed && committed->frame.tick == 1);
        const auto committedTick = tick;

        // The next authorized packet is distinct and pending while replay still
        // uses the previous count, vertices, and pixels without any upload.
        CHECK(
            wait_for_worker_frame(instance, *values, error, INDEXED_U16_SEED, tick, committedTick));
        const auto pending = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(pending && pending->tick == tick && pending->frame.tick == committedTick);
        const auto beforePendingOwner = upload_probe::calls;
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforePendingOwner);
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "denied newer owner preserves the committed frame"));
        const auto beforePendingReplay = upload_probe::calls;
        CHECK(render(instance, source, target, WindowDrawMode::Replay, committedTick, error));
        CHECK(upload_probe::calls == beforePendingReplay);
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "replay during a newer pending U16 packet is unchanged"));
        CHECK(instance.authorize_worker_window(tick, *pool, error));
        const auto beforeTransparentCommit = upload_probe::calls;
        const auto beforeTransparentBytes = upload_probe::bytes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforeTransparentCommit + 3);
        CHECK(upload_probe::bytes == beforeTransparentBytes + 156);
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 255, 0, 0},
            "transparent last triangle replaces RGB and alpha"));
        committed = instance.window_pose(WindowPoseSelection::Committed);
        CHECK(committed && committed->frame.tick == committedTick);
        const auto transparentTick = tick;

        // Only vertices 0..2 are now referenced. The F32 upload prefixes and the
        // active index count shrink together; stale tail indices would draw the
        // old transparent triangle over this blue result.
        CHECK(wait_for_worker_frame(
            instance, *values, error, INDEXED_U16_SEED, tick, transparentTick));
        const auto shortStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(shortStage && shortStage->frame.tick == transparentTick);
        CHECK(instance.authorize_worker_window(tick, *pool, error));
        const auto beforeShortCommit = upload_probe::calls;
        const auto beforeShortBytes = upload_probe::bytes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforeShortCommit + 3);
        CHECK(upload_probe::bytes == beforeShortBytes + 78);
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 0, 255, 255},
            "short U16 prefix fetches only three F32 vertices and three indices"));
        const auto shortTick = tick;

        // An empty staged EBO and empty F32 prefixes must publish a zero draw
        // count, not replay any old index or vertex tail.
        CHECK(wait_for_worker_frame(instance, *values, error, INDEXED_U16_SEED, tick, shortTick));
        const auto emptyStage = instance.window_pose(WindowPoseSelection::Staged);
        CHECK(emptyStage && emptyStage->frame.tick == shortTick);
        CHECK(instance.authorize_worker_window(tick, *pool, error));
        const auto beforeEmptyCommit = upload_probe::calls;
        const auto beforeEmptyBytes = upload_probe::bytes;
        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
        CHECK(upload_probe::calls == beforeEmptyCommit);
        CHECK(upload_probe::bytes == beforeEmptyBytes);
        CHECK(pixel_is(target.pixel(16, 16),
            {0, 0, 0, 0},
            "empty U16 worker output commits a zero-count draw"));

        // A genuine U32 draw reaches gl_VertexID 65536 with only a 12-byte EBO:
        // no oversized vertex buffer is needed because the shader uses no attrs.
        auto wide_package = make_u32_worker_package(wasm);
        const auto wideValues = parameter_values(wide_package);
        CHECK(wideValues.has_value());
        if (!wideValues) return false;
        Program wide_program;
        const bool widePrepared = wide_program.initialize_window(
            std::move(wide_package), *wideValues, error, eglGetProcAddress);
        if (!widePrepared) std::fprintf(stderr, "U32 worker preparation: %s\n", error.c_str());
        CHECK(widePrepared);
        if (g_failures) return false;
        const TargetImage wideTarget(32, 32);
        CHECK(wideTarget.valid);
        Instance wide;
        std::uint64_t wide_tick = 0;
        const auto beforeWideUploads = upload_probe::calls;
        const auto beforeWideBytes = upload_probe::bytes;
        const auto beforeWideDraws = draw_probe::indexed_calls;
        CHECK(start_indexed_worker(wide,
            wide_program,
            *wideValues,
            *pool,
            source,
            wideTarget,
            INDEXED_U32_SEED,
            wide_tick,
            error));
        CHECK(upload_probe::calls == beforeWideUploads + 1);
        CHECK(upload_probe::bytes == beforeWideBytes + 12);
        CHECK(draw_probe::indexed_calls == beforeWideDraws + 1);
        CHECK(pixel_is(wideTarget.pixel(16, 16),
            {255, 255, 255, 255},
            "U32 vertex_id 65536 renders without a large vertex buffer"));

        // After one valid indexed commit, a second-upload failure must retire the
        // owner and make its old receipt unavailable for replay.
        const auto faultProof = [&](bool fail_draw) {
            const TargetImage faultTarget(32, 32);
            CHECK(faultTarget.valid);
            Instance fault;
            std::uint64_t fault_tick = 0;
            CHECK(start_indexed_worker(fault,
                program,
                *values,
                *pool,
                source,
                faultTarget,
                INDEXED_U16_SEED,
                fault_tick,
                error));
            const auto oldCommitTick = fault_tick;
            CHECK(wait_for_worker_frame(
                fault, *values, error, INDEXED_U16_SEED, fault_tick, oldCommitTick));
            CHECK(fault.authorize_worker_window(fault_tick, *pool, error));
            faultTarget.fill(OLD_PIXEL);
            const auto beforeUploads = upload_probe::calls;
            const auto beforeBytes = upload_probe::bytes;
            const auto beforeDraws = draw_probe::indexed_calls;
            if (fail_draw) {
                draw_probe::fail_next_elements = true;
            } else {
                upload_probe::armed_calls = 0;
                upload_probe::fail_second = true;
            }
            CHECK(!render(fault, source, faultTarget, WindowDrawMode::Owner, fault_tick, error));
            CHECK(fault.window_pose(WindowPoseSelection::Committed) == nullptr);
            if (fail_draw) {
                CHECK(!draw_probe::fail_next_elements);
                CHECK(draw_probe::indexed_calls == beforeDraws + 1);
                CHECK(upload_probe::calls == beforeUploads + 3);
                CHECK(upload_probe::bytes == beforeBytes + 156);
            } else {
                CHECK(!upload_probe::fail_second);
                CHECK(upload_probe::armed_calls == 2);
                CHECK(upload_probe::calls == beforeUploads + 2);
                CHECK(upload_probe::bytes == beforeBytes + 48);
                CHECK(draw_probe::indexed_calls == beforeDraws);
            }
            const auto failedPixel = faultTarget.pixel(16, 16);
            const auto beforeFailedReplay = upload_probe::calls;
            CHECK(
                !render(fault, source, faultTarget, WindowDrawMode::Replay, oldCommitTick, error));
            CHECK(upload_probe::calls == beforeFailedReplay);
            CHECK(pixel_is(faultTarget.pixel(16, 16),
                failedPixel,
                fail_draw ? "failed indexed draw cannot replay stale output"
                          : "failed second upload cannot replay stale output"));
        };
        faultProof(false);
        faultProof(true);
        return g_failures == 0;
    }

    void window_handoff_host_transfer(
        const std::string &handoff_wasm, const std::string &worker_wasm) {
        constexpr std::size_t handoffBytes = 15080;
        auto package = make_package(handoff_wasm);
        package.events = {Event::Resize};
        package.blur_mask = true;
        package.window_lifecycle->handoff_bytes = handoffBytes;
        package.passes[2].cpu = "project_handoff";
        package.passes.back().fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() {
                color = hypr_blur_mask ? vec4(hypr_sample_source(hypr_uv).r)
                    : vertex_tint * tint * phase;
            }
        )";
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program producer_program;
        const bool producerPrepared = producer_program.initialize_window(
            std::move(package), *values, error, eglGetProcAddress);
        CHECK(producerPrepared);
        if (!producerPrepared) return;
        Instance producer;
        const SourceImage source;
        const SourceImage shapeSource;
        shapeSource.set({197, 9, 23, 0});
        const TargetImage target(32, 32);
        const TargetImage matte(32, 32);
        CHECK(target.valid && matte.valid && producer.initialize(producer_program, 32, 32, error));
        if (!target.valid || !matte.valid || g_failures) return;
        const WindowMatteTarget matteRequest{
            matte.target.framebuffer, matte.target.texture, &shapeSource.source};

        const auto resizeObservation = [](std::uint64_t tick) {
            const unsigned width = tick == 1 ? 32 : 40;
            auto input = observation(tick, Event::Resize, ACQUISITION_SEED, EVENT_SEED, width, 32);
            input.previous_event = tick == 1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT : HyprimateResize;
            input.flags |= HyprimateWindowMovementEnabled;
            if (tick > 1) {
                input.motion_flags |= HyprimateWindowResized;
                input.motion_from_body[2] = input.motion_from_capture[2] = 32;
            }
            return input;
        };

        CHECK(observe_project(producer, resizeObservation(1), *values, error));
        CHECK(producer.take_window_handoff().bytes.empty());
        CHECK(observe_project(producer, resizeObservation(2), *values, error));
        CHECK(producer.take_window_handoff().bytes.empty());
        CHECK(producer.render_window_pair(
            source.source, target.target, WindowDrawMode::Owner, 2, &matteRequest, error));
        const auto transferred = producer.take_window_handoff();
        CHECK(transferred.serial == 2 && transferred.bytes.size() == handoffBytes);
        if (transferred.serial != 2 || transferred.bytes.size() != handoffBytes) return;
        CHECK(transferred.bytes[0] == std::byte{'P'} && transferred.bytes[1] == std::byte{'I'} &&
              transferred.bytes[2] == std::byte{'H'} && transferred.bytes[3] == std::byte{'1'});
        for (std::size_t i = 4; i < transferred.bytes.size(); ++i)
            CHECK(transferred.bytes[i] == static_cast<std::byte>((i * 37U + 11U) & 0xffU));

        Instance failed;
        const TargetImage failedColor(32, 32);
        const TargetImage failedMatte(32, 32);
        CHECK(failedColor.valid && failedMatte.valid &&
              failed.initialize(producer_program, 32, 32, error));
        if (!failedColor.valid || !failedMatte.valid || g_failures) return;
        CHECK(observe_project(failed, resizeObservation(1), *values, error));
        const WindowMatteTarget failedRequest{
            failedMatte.target.framebuffer, failedMatte.target.texture, &shapeSource.source};
        CHECK(failed.render_window_pair(
            source.source, failedColor.target, WindowDrawMode::Owner, 1, &failedRequest, error));
        const auto oldCommit = failed.window_pose(WindowPoseSelection::Committed);
        CHECK(oldCommit && oldCommit->tick == 1);
        if (!oldCommit) return;
        const auto oldCommitTick = oldCommit->tick;
        const auto previousHandoff = failed.take_window_handoff();
        CHECK(previousHandoff.serial == oldCommitTick &&
              previousHandoff.bytes.size() == handoffBytes);
        CHECK(observe_project(failed, resizeObservation(2), *values, error));
        const auto pendingResize = failed.window_pose(WindowPoseSelection::Staged);
        CHECK(pendingResize && pendingResize->tick == 2);
        draw_probe::fail_on_framebuffer = static_cast<GLint>(failedMatte.target.framebuffer);
        CHECK(!failed.render_window_pair(
            source.source, failedColor.target, WindowDrawMode::Owner, 2, &failedRequest, error));
        CHECK(draw_probe::fail_on_framebuffer == 0);
        draw_probe::fail_on_framebuffer = 0;
        const auto afterFailedPair = failed.window_pose(WindowPoseSelection::Committed);
        CHECK(!afterFailedPair || afterFailedPair->tick == oldCommitTick);
        CHECK(failed.take_window_handoff().bytes.empty());
        failedColor.fill(OLD_PIXEL);
        failedMatte.fill(OLD_PIXEL);
        const auto beforeHiddenReplay = upload_probe::calls;
        CHECK(!failed.render_window_pair(source.source,
            failedColor.target,
            WindowDrawMode::Replay,
            oldCommitTick,
            &failedRequest,
            error));
        CHECK(upload_probe::calls == beforeHiddenReplay);
        CHECK(pixel_is(failedColor.pixel(16, 16),
            OLD_PIXEL,
            "failed paired resize cannot replay hidden new color buffers"));
        CHECK(pixel_is(failedMatte.pixel(16, 16),
            OLD_PIXEL,
            "failed paired resize cannot replay hidden new matte buffers"));

        auto close_package = make_worker_package(worker_wasm);
        close_package.events = {Event::Close};
        close_package.window_lifecycle->worker_version = 3;
        close_package.window_lifecycle->handoff_bytes = handoffBytes;
        const auto closeValues = parameter_values(close_package);
        CHECK(closeValues.has_value());
        if (!closeValues) return;
        Program close_program;
        const bool closePrepared = close_program.initialize_window(
            std::move(close_package), *closeValues, error, eglGetProcAddress);
        CHECK(closePrepared);
        if (!closePrepared) return;
        Instance close_instance;
        CHECK(close_instance.initialize(close_program, 32, 32, error));
        if (g_failures) return;
        CHECK(!close_instance.set_window_handoff(
            std::span<const std::byte>(transferred.bytes).first(handoffBytes - 1),
            transferred.serial));
        CHECK(!close_instance.set_window_handoff(transferred.bytes, 0));
        CHECK(close_instance.set_window_handoff(transferred.bytes, transferred.serial));
        CHECK(!close_instance.set_window_handoff(transferred.bytes, transferred.serial));
    }

    void v3_worker_move_resize_admission(const std::string &worker_wasm) {
        const std::array<double, 4> oldCapture{100, 100, 32, 32};
        const double fixedNear[4]{100, 100, 40, 40};
        const double fixedFar[4]{92, 92, 40, 40};
        const double shifted[4]{101, 101, 40, 40};
        CHECK(motion_pose_current(10, 7, oldCapture, fixedNear, true));
        CHECK(motion_pose_current(10, 7, oldCapture, fixedFar, true));
        CHECK(!motion_pose_current(10, 6, oldCapture, fixedNear, true));
        CHECK(!motion_pose_current(10, 9, oldCapture, shifted, true));
        for (const auto [event, handoff] : {std::pair{Event::Move, false},
                 std::pair{Event::Resize, false},
                 std::pair{Event::Move, true}}) {
            auto package = make_worker_package(worker_wasm);
            package.events = {event};
            package.window_lifecycle->worker_version = 3;
            if (handoff)
                package.window_lifecycle->handoff_bytes =
                    hyprimate::paper_interaction_handoff::HANDOFF_BYTES;
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) continue;
            Program program;
            std::string error;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            CHECK(prepared);
            if (!prepared) continue;
            Instance instance;
            const SourceImage source;
            const TargetImage target(32, 32);
            const auto pool = make_window_worker_pool();
            CHECK(target.valid && pool && instance.initialize(program, 32, 32, error));
            if (!target.valid || !pool) continue;
            bool drawn = false;
            std::uint64_t drawn_tick = 0;
            for (std::uint64_t tick = 1; tick <= 48 && !drawn; ++tick) {
                const auto width = event == Event::Resize && tick > 1 ? 40U : 32U;
                auto input = observation(
                    tick, event, handoff ? 0xface1234U : ACQUISITION_SEED, EVENT_SEED, width, 32);
                input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                input.flags |= HyprimateWindowMovementEnabled;
                input.screen[2] = input.work_area[2] = 32;
                if (event == Event::Resize && tick > 1) {
                    input.motion_flags |= HyprimateWindowResized;
                    input.motion_from_body[2] = input.motion_from_capture[2] = 32;
                }
                HyprimateWindowStepResultV1 step{};
                CHECK(instance.observe_window(input, *values, step, error));
                input.phase = HyprimateWindowProject;
                input.delta_s = 0;
                auto frame = worker_frame(input);
                frame.event = event;
                const auto status = instance.project_worker_window(input, frame, error);
                CHECK(status != WindowProjectStatus::Error &&
                      status != WindowProjectStatus::Complete);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                if (status == WindowProjectStatus::Staged) {
                    const auto *pose = instance.window_pose(WindowPoseSelection::Staged);
                    CHECK(pose && tick >= pose->frame.tick && tick - pose->frame.tick <= 3);
                    CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                    if (handoff) {
                        instance.revoke_window_worker();
                        CHECK(instance.take_window_handoff().bytes.empty());
                    }
                    drawn_tick = tick;
                    drawn = true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{16});
            }
            CHECK(drawn);
            if (drawn && event == Event::Resize && !handoff) {
                const auto *committed_pose = instance.window_pose(WindowPoseSelection::Committed);
                CHECK(committed_pose && committed_pose->tick == drawn_tick);
                if (committed_pose) {
                    const auto committedFrameTick = committed_pose->frame.tick;
                    CHECK(committedFrameTick <= drawn_tick);
                    const auto retainedPixel = target.pixel(16, 16);
                    std::this_thread::sleep_for(std::chrono::milliseconds{16});
                    const auto submit = [&](std::uint64_t tick, double capture_x) {
                        auto input = observation(tick, event, ACQUISITION_SEED, EVENT_SEED, 40, 32);
                        input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                        input.flags |= HyprimateWindowMovementEnabled;
                        input.screen[2] = input.work_area[2] = 32;
                        input.motion_flags |= HyprimateWindowResized;
                        input.motion_from_body[2] = input.motion_from_capture[2] = 32;
                        input.body[0] = input.capture[0] = input.goal_body[0] =
                            input.rest_capture[0] = input.motion_body[0] = input.motion_capture[0] =
                                capture_x;
                        HyprimateWindowStepResultV1 step{};
                        CHECK(instance.observe_window(input, *values, step, error));
                        input.phase = HyprimateWindowProject;
                        input.delta_s = 0;
                        auto frame = worker_frame(input);
                        frame.event = event;
                        return instance.project_worker_window(input, frame, error);
                    };
                    // Age three from the committed source frame is still usable:
                    // a fresh packet stages, or the committed fallback returns.
                    std::uint64_t tick = drawn_tick;
                    auto status = WindowProjectStatus::Awaiting;
                    while (tick < drawn_tick + 3) {
                        ++tick;
                        status = submit(tick, 0);
                        CHECK(status != WindowProjectStatus::Error &&
                              status != WindowProjectStatus::Complete);
                        if (status == WindowProjectStatus::Staged) break;
                        CHECK(instance.authorize_worker_window(tick, *pool, error));
                        std::this_thread::sleep_for(std::chrono::milliseconds{2});
                    }
                    CHECK(status == WindowProjectStatus::Staged ||
                          status == WindowProjectStatus::Committed);
                    const auto replayUploads = upload_probe::calls;
                    CHECK(render(
                        instance, source, target, WindowDrawMode::Replay, drawn_tick, error));
                    CHECK(upload_probe::calls == replayUploads);
                    CHECK(target.pixel(16, 16) == retainedPixel);
                    // Displacing both x edges breaks the resize anchor for the
                    // selected packet and for the committed pose alike.
                    ++tick;
                    status = submit(tick, 8);
                    CHECK(status == WindowProjectStatus::Awaiting);
                    CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
                    CHECK(instance.authorize_worker_window(tick, *pool, error));
                    // Age four (past every stable packet origin above, hence
                    // past the committed frame too) also falls back to native,
                    // without erasing the committed pose itself.
                    tick += 4;
                    status = submit(tick, 0);
                    CHECK(status == WindowProjectStatus::Awaiting);
                    CHECK(instance.window_pose(WindowPoseSelection::Staged) == nullptr);
                    const auto *retained = instance.window_pose(WindowPoseSelection::Committed);
                    CHECK(retained && retained->tick == drawn_tick &&
                          retained->frame.tick == committedFrameTick);
                    CHECK(instance.authorize_worker_window(tick, *pool, error));
                    // A fresh packet for the current capture recovers staging
                    // and owner rendering; the Awaiting arms are not fatal.
                    bool recovered = false;
                    for (unsigned attempt = 0; attempt < 40 && !recovered; ++attempt) {
                        ++tick;
                        status = submit(tick, 0);
                        CHECK(status != WindowProjectStatus::Error &&
                              status != WindowProjectStatus::Complete);
                        CHECK(instance.authorize_worker_window(tick, *pool, error));
                        if (status == WindowProjectStatus::Staged) {
                            CHECK(render(
                                instance, source, target, WindowDrawMode::Owner, tick, error));
                            recovered = true;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds{2});
                    }
                    CHECK(recovered);
                }
            }
        }
    }

    void v3_normalized_indexed_motion(const std::string &wasm) {
        for (const auto event : {Event::Move, Event::Resize})
            for (const double scale : {1.0, 1.5}) {
                auto package = make_indexed_worker_package(wasm);
                package.events = {event};
                package.window_lifecycle->worker_version = 3;
                package.window_lifecycle->worker_normalized = true;
                package.window_lifecycle->motion_trigger = WindowMotionTrigger::Translation;
                package.passes.back().fragment = R"(
                layout(location = 0) out highp vec4 color;
                void main() { color = vec4(0.2, 0.4, 0.6, 1.0); }
            )";
                const auto values = parameter_values(package);
                CHECK(values.has_value());
                if (!values) continue;
                Program program;
                std::string error;
                const bool prepared = program.initialize_window(
                    std::move(package), *values, error, eglGetProcAddress);
                CHECK(prepared);
                if (!prepared) continue;
                Instance instance;
                const SourceImage source;
                const TargetImage target(32, 32);
                const auto pool = make_window_worker_pool();
                CHECK(target.valid && pool && instance.initialize(program, 32, 32, error));
                if (!target.valid || !pool) continue;
                bool drawn = false;
                for (std::uint64_t tick = 1; tick <= 48 && !drawn; ++tick) {
                    auto input = observation(tick, event, INDEXED_U16_SEED, EVENT_SEED);
                    input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                    input.flags |= HyprimateWindowMovementEnabled;
                    input.scale = scale;
                    HyprimateWindowStepResultV1 step{};
                    CHECK(instance.observe_window(input, *values, step, error));
                    input.phase = HyprimateWindowProject;
                    input.delta_s = 0;
                    auto frame = worker_frame(input);
                    frame.event = event;
                    const auto status = instance.project_worker_window(input, frame, error);
                    CHECK(status != WindowProjectStatus::Error &&
                          status != WindowProjectStatus::Complete);
                    CHECK(instance.authorize_worker_window(tick, *pool, error));
                    if (status == WindowProjectStatus::Staged) {
                        const auto calls = draw_probe::indexed_calls;
                        CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                        CHECK(draw_probe::indexed_calls == calls + 1);
                        CHECK(pixel_is(target.pixel(16, 16),
                            {51, 102, 153, 255},
                            "normalized worker raster at fixed scale"));
                        CHECK(
                            !render(instance, source, target, WindowDrawMode::Replay, tick, error));
                        drawn = true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{16});
                }
                CHECK(drawn);
                if (drawn) {
                    auto changed = observation(31, event, INDEXED_U16_SEED, EVENT_SEED);
                    changed.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                    changed.flags |= HyprimateWindowMovementEnabled;
                    changed.scale = scale == 1.0 ? 1.5 : 1.0;
                    HyprimateWindowStepResultV1 step{};
                    CHECK(!instance.observe_window(changed, *values, step, error));
                    CHECK(!instance.authorize_worker_window(changed.tick, *pool, error));
                    CHECK(!render(
                        instance, source, target, WindowDrawMode::Owner, changed.tick, error));
                }
            }
    }

    void v3_motion_backpressure(const std::string &wasm) {
        for (const auto event : {Event::Move, Event::Resize}) {
            for (const bool full : {false, true})
                for (unsigned outcome = 0; outcome < 4; ++outcome) {
                    auto package = make_indexed_worker_package(wasm);
                    package.events = {event};
                    package.window_lifecycle->worker_version = 3;
                    package.window_lifecycle->worker_normalized = outcome != 3;
                    package.window_lifecycle->motion_trigger = WindowMotionTrigger::Translation;
                    package.passes.back().fragment = R"(
                    in highp vec4 vertex_tint;
                    layout(location = 0) out highp vec4 color;
                    void main() { color = vec4(vertex_tint.r, hypr_size.x / 64.0, 0.0, 1.0); }
                )";
                    const auto values = parameter_values(package);
                    CHECK(values.has_value());
                    if (!values) continue;
                    Program program;
                    Instance instance;
                    const SourceImage source;
                    const TargetImage target(32, 32);
                    const auto pool =
                        std::make_shared<hyprimate::wasm::WindowWorkerPool>(1, WORKER_TEST_HOOKS);
                    std::string error;
                    CHECK(program.initialize_window(
                        std::move(package), *values, error, eglGetProcAddress));
                    CHECK(target.valid && instance.initialize(program, 32, 32, error));
                    if (g_failures) continue;
                    const hyprimate::ScopeExit releaseGate{[&]() noexcept {
                        worker_lane_gate.store(3, std::memory_order_release);
                        worker_lane_gate.notify_all();
                    }};
                    const auto heldFlag =
                        event == Event::Move ? HyprimateWindowMoveHeld : HyprimateWindowResizeHeld;
                    const std::uint64_t seed = UINT64_C(0x725192c0) |
                                               (event == Event::Resize ? 1U : 0U) |
                                               (full ? 2U : 0U);
                    const auto submit = [&](std::uint64_t tick,
                                            double delta,
                                            bool held,
                                            bool sample,
                                            unsigned width) {
                        auto input = observation(tick, event, seed, EVENT_SEED, width, 32);
                        input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                        input.flags |= HyprimateWindowMovementEnabled | (held ? heldFlag : 0);
                        input.delta_s = delta;
                        input.screen[2] = input.work_area[2] = 32;
                        if (!sample) {
                            input.motion_flags = 0;
                            std::fill(std::begin(input.motion_from_body),
                                std::end(input.motion_from_body),
                                0);
                            std::fill(std::begin(input.motion_from_capture),
                                std::end(input.motion_from_capture),
                                0);
                            std::fill(
                                std::begin(input.motion_body), std::end(input.motion_body), 0);
                            std::fill(std::begin(input.motion_capture),
                                std::end(input.motion_capture),
                                0);
                        } else {
                            input.motion_body[0] = input.motion_capture[0] = tick == 101 ? 10 : 2;
                        }
                        HyprimateWindowStepResultV1 step{};
                        if (!instance.observe_window(input, *values, step, error)) {
                            CHECK(false);
                            return WindowProjectStatus::Error;
                        }
                        auto frame = worker_frame(input);
                        frame.event = event;
                        input.phase = HyprimateWindowProject;
                        input.delta_s = 0;
                        const auto status = instance.project_worker_window(input, frame, error);
                        CHECK(status != WindowProjectStatus::Error &&
                              status != WindowProjectStatus::Complete);
                        return status;
                    };
                    auto status = submit(1, 0, true, false, 32);
                    CHECK(status == WindowProjectStatus::Awaiting);
                    CHECK(instance.authorize_worker_window(1, *pool, error));
                    std::uint64_t tick = 1;
                    const auto deadline =
                        std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                    do {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        status = submit(++tick, 0, true, false, 32);
                        if (status == WindowProjectStatus::Staged) break;
                        CHECK(instance.authorize_worker_window(tick, *pool, error));
                    } while (tick < 40 && std::chrono::steady_clock::now() < deadline);
                    CHECK(status == WindowProjectStatus::Staged);
                    if (status != WindowProjectStatus::Staged) continue;
                    worker_lane_gate.store(1, std::memory_order_release);
                    CHECK(instance.authorize_worker_window(tick, *pool, error));
                    const auto gateDeadline =
                        std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                    while (worker_lane_gate.load(std::memory_order_acquire) != 2 &&
                           std::chrono::steady_clock::now() < gateDeadline)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    CHECK(worker_lane_gate.load(std::memory_order_acquire) == 2);
                    if (worker_lane_gate.load(std::memory_order_acquire) != 2) continue;
                    CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                    bool rejected = false;
                    for (unsigned filler = 0; filler < (full ? 40U : 4U); ++filler) {
                        ++tick;
                        status = submit(tick, full ? 0 : 0.04, true, false, 32);
                        const bool authorized =
                            instance.authorize_worker_window(tick, *pool, error);
                        if (outcome == 3 && !authorized) {
                            rejected = true;
                            break;
                        }
                        CHECK(authorized);
                        if (status == WindowProjectStatus::Staged ||
                            (outcome != 3 && status == WindowProjectStatus::Committed))
                            CHECK(render(
                                instance, source, target, WindowDrawMode::Owner, tick, error));
                        if (!full && filler == 3) break;
                    }
                    if (outcome == 3) {
                        CHECK(rejected);
                        continue;
                    }
                    const auto serial = instance.window_worker_serial(false);
                    CHECK(serial != 0);
                    const auto uploads = upload_probe::calls;
                    const unsigned width = event == Event::Resize ? 40 : 32;
                    for (std::uint64_t current = 100; current <= 104; ++current) {
                        status = submit(current, 0.04, current != 103, current <= 101, width);
                        CHECK(status == WindowProjectStatus::Committed);
                        CHECK(instance.authorize_worker_window(current, *pool, error));
                        CHECK(render(
                            instance, source, target, WindowDrawMode::Owner, current, error));
                        CHECK(instance.window_worker_serial(false) == serial);
                        CHECK(upload_probe::calls == uploads);
                    }
                    CHECK(pixel_is(target.pixel(16, 16),
                        {51, static_cast<std::uint8_t>(width == 40 ? 159 : 128), 0, 255},
                        "pressure redraw uses current normalized extent"));
                    if (outcome == 1) {
                        status = submit(105, 0.04, false, false, width);
                        CHECK(status == WindowProjectStatus::Committed);
                        CHECK(!instance.authorize_worker_window(105, *pool, error));
                        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 105, error));
                        continue;
                    }
                    if (outcome == 2) {
                        instance.revoke_window_worker();
                        CHECK(!render(instance, source, target, WindowDrawMode::Owner, 104, error));
                        CHECK(!instance.authorize_worker_window(105, *pool, error));
                        continue;
                    }
                    worker_lane_gate.store(3, std::memory_order_release);
                    worker_lane_gate.notify_all();
                    bool received = false;
                    const auto recoveryDeadline =
                        std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                    for (std::uint64_t current = 105;
                        current < 200 && std::chrono::steady_clock::now() < recoveryDeadline;
                        ++current) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        status = submit(current, 0, true, false, width);
                        if (status == WindowProjectStatus::Error) break;
                        CHECK(instance.authorize_worker_window(current, *pool, error));
                        if (status == WindowProjectStatus::Staged) {
                            const auto *pose = instance.window_pose(WindowPoseSelection::Staged);
                            const auto receipt = pose ? pose->frame.tick : 0;
                            CHECK(render(
                                instance, source, target, WindowDrawMode::Owner, current, error));
                            if (receipt == 104) {
                                CHECK(pixel_is(target.pixel(16, 16),
                                    {204,
                                        static_cast<std::uint8_t>(width == 40 ? 159 : 128),
                                        0,
                                        255},
                                    "deferred endpoint and ordered edges reached the guest"));
                                received = true;
                                break;
                            }
                        }
                    }
                    CHECK(received);
                    instance.revoke_window_worker();
                    CHECK(!instance.authorize_worker_window(200, *pool, error));
                }
        }
    }

    void v3_worker_edge_admission(const std::string &wasm) {
        auto package = make_worker_package(wasm);
        package.events = {Event::Close};
        package.window_lifecycle->worker_version = 3;
        package.window_lifecycle->close_edge.emplace();
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        std::string error;
        CHECK(program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        for (std::uint32_t edge = HyprimateWindowEdgeTop; edge <= HyprimateWindowEdgeRight;
            ++edge) {
            Instance instance;
            CHECK(instance.initialize(program, 32, 32, error));
            auto input = observation(1, Event::Close);
            input.flags |= HyprimateWindowDying;
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.edge = edge;
            input.edge_frame[0] = 1;
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, *values, step, error));
            input.tick = 2;
            input.edge =
                edge == HyprimateWindowEdgeTop ? HyprimateWindowEdgeBottom : HyprimateWindowEdgeTop;
            CHECK(!instance.observe_window(input, *values, step, error));
        }
        Instance missing;
        CHECK(missing.initialize(program, 32, 32, error));
        auto input = observation(1, Event::Close);
        input.flags |= HyprimateWindowDying;
        input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        HyprimateWindowStepResultV1 step{};
        CHECK(!missing.observe_window(input, *values, step, error));
    }

    void v3_worker_obstacle_admission(const std::string &wasm) {
        std::string error;
        HyprimateWindowWorkerObstaclesV3 obstacles{};
        auto undeclared = make_worker_package(wasm);
        undeclared.window_lifecycle->worker_version = 3;
        const auto values = parameter_values(undeclared);
        CHECK(values.has_value());
        if (!values) return;
        Program legacy_program;
        CHECK(legacy_program.initialize_window(
            std::move(undeclared), *values, error, eglGetProcAddress));
        Instance legacy;
        CHECK(legacy.initialize(legacy_program, 32, 32, error));
        CHECK(!legacy.set_window_obstacles(obstacles));

        auto declared = make_worker_package(wasm);
        declared.window_lifecycle->worker_version = 3;
        declared.window_lifecycle->worker_obstacles = true;
        Program program;
        CHECK(program.initialize_window(std::move(declared), *values, error, eglGetProcAddress));
        Instance instance;
        CHECK(instance.initialize(program, 32, 32, error));
        CHECK(instance.set_window_obstacles(obstacles));
        obstacles.count = 1;
        obstacles.boxes[0][2] = obstacles.boxes[0][3] = 1;
        CHECK(instance.set_window_obstacles(obstacles));
        obstacles.count = HYPRIMATE_WINDOW_WORKER_MAX_OBSTACLES;
        for (auto &box : obstacles.boxes) box[2] = box[3] = 1;
        CHECK(instance.set_window_obstacles(obstacles));
        ++obstacles.count;
        CHECK(!instance.set_window_obstacles(obstacles));
        --obstacles.count;
        obstacles.boxes[0][0] = std::numeric_limits<double>::quiet_NaN();
        CHECK(!instance.set_window_obstacles(obstacles));
        obstacles = {};
        obstacles.boxes[31][1] = 1;
        CHECK(!instance.set_window_obstacles(obstacles));
    }

    void v3_open_close_host_adapter(
        const std::string &close_wasm, hyprimate::compute::Backend backend) {
        (void)backend;
        auto package = make_worker_package(close_wasm);
        package.events = {Event::Open, Event::Close};
        package.window_lifecycle->worker_version = 3;
        package.window_lifecycle->continue_open_to_close = true;
        auto open_values = parameter_values(package);
        CHECK(open_values.has_value());
        if (!open_values) return;
        const auto closeValues = bank(0.F, 0.F, 1.F);
        std::string error;
        Program program;
        CHECK(
            program.initialize_window(std::move(package), *open_values, error, eglGetProcAddress));
        if (g_failures) return;
        Instance instance;
        const SourceImage source;
        const TargetImage target(32, 32);
        const auto pool = make_window_worker_pool();
        CHECK(target.valid && pool && instance.initialize(program, 32, 32, error));
        if (!target.valid || !pool || g_failures) return;

        std::uint64_t open_draw_tick = 0;
        for (std::uint64_t tick = 1; tick <= 20 && !open_draw_tick; ++tick) {
            auto input = observation(tick, Event::Open);
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.flags |= HyprimateWindowOpenEnabled;
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, *open_values, step, error));
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            auto frame = worker_frame(input);
            frame.event = Event::Open;
            const auto status = instance.project_worker_window(input, frame, error);
            CHECK(status != WindowProjectStatus::Error && status != WindowProjectStatus::Complete);
            CHECK(instance.authorize_worker_window(tick, *pool, error));
            if (status == WindowProjectStatus::Staged) {
                const auto staged = instance.window_pose(WindowPoseSelection::Staged);
                CHECK(staged && staged->frame.event == Event::Open);
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                open_draw_tick = tick;
                CHECK(instance.window_worker_serial(false) == 1);
                CHECK(pixel_is(target.pixel(16, 16),
                    {255, 0, 0, 255},
                    "v3 Open pose reaches the owner before Close"));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        CHECK(open_draw_tick != 0);
        if (!open_draw_tick) return;
        CHECK(instance.accept_window_worker_raster(instance.window_worker_serial(false)));
        CHECK(instance.suspend_window_worker_for_close());

        const auto makeCloseObservation = [](std::uint64_t tick) {
            auto input = observation(tick, Event::Close);
            input.previous_event = HyprimateOpen;
            input.flags |= HyprimateWindowDying;
            return input;
        };
        const auto closeTick = open_draw_tick + 1;
        auto close_input = makeCloseObservation(closeTick);
        HyprimateWindowStepResultV1 close_step{};
        CHECK(instance.observe_window(close_input, closeValues, close_step, error));
        close_input.phase = HyprimateWindowProject;
        close_input.delta_s = 0;
        auto close_frame = worker_frame(close_input);
        close_frame.event = Event::Close;
        const auto closeStatus = instance.project_worker_window(close_input, close_frame, error);
        CHECK(closeStatus == WindowProjectStatus::Awaiting);
        CHECK(!render(instance, source, target, WindowDrawMode::Owner, closeTick, error));
        CHECK(instance.window_worker_serial(false) == 1);
        CHECK(instance.authorize_worker_window(closeTick, *pool, error));
        const auto beforeBridge = upload_probe::calls;
        target.fill(OLD_PIXEL);
        CHECK(render(instance, source, target, WindowDrawMode::Replay, open_draw_tick, error));
        CHECK(upload_probe::calls == beforeBridge);
        CHECK(instance.window_worker_serial(false) == 1);
        CHECK(pixel_is(target.pixel(16, 16),
            {255, 0, 0, 255},
            "authorized Close replays the Open predecessor without advancing"));

        bool close_drawn = false;
        auto latest_close_tick = closeTick;
        for (std::uint64_t tick = closeTick + 1; tick <= closeTick + 20 && !close_drawn; ++tick) {
            auto input = makeCloseObservation(tick);
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, closeValues, step, error));
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            auto frame = worker_frame(input);
            frame.event = Event::Close;
            const auto status = instance.project_worker_window(input, frame, error);
            CHECK(status != WindowProjectStatus::Error && status != WindowProjectStatus::Complete);
            if (status == WindowProjectStatus::Staged) {
                const auto staged = instance.window_pose(WindowPoseSelection::Staged);
                CHECK(staged && staged->frame.event == Event::Close);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                target.fill(OLD_PIXEL);
                CHECK(render(
                    instance, source, target, WindowDrawMode::Replay, open_draw_tick, error));
                CHECK(pixel_is(target.pixel(16, 16),
                    {255, 0, 0, 255},
                    "pending Close replays only its last committed Open pose"));
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                CHECK(instance.window_worker_serial(false) > 1);
                CHECK(pixel_is(target.pixel(16, 16),
                    {0, 0, 255, 255},
                    "same-Store Close observes the new parameter bank"));
                close_drawn = true;
                latest_close_tick = tick;
            } else {
                CHECK(instance.authorize_worker_window(tick, *pool, error));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        CHECK(close_drawn);
        if (close_drawn) {
            const auto committed = instance.window_pose(WindowPoseSelection::Committed);
            CHECK(committed && committed->tick == latest_close_tick &&
                  committed->frame.event == Event::Close);
        }
    }
    void v3_older_confirmed_open_is_replayed(const std::string &wasm) {
        auto package = make_worker_package(wasm);
        package.events = {Event::Open, Event::Close};
        package.window_lifecycle->worker_version = 3;
        package.window_lifecycle->continue_open_to_close = true;
        package.window_lifecycle->presentation_checkpoints = 3;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program program;
        CHECK(program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        const SourceImage source;
        const TargetImage target(32, 32);
        const auto pool = std::make_shared<hyprimate::wasm::WindowWorkerPool>(
            hyprimate::wasm::WindowWorkerPool::default_lane_count(), WORKER_TEST_HOOKS);
        CHECK(target.valid && pool && instance.initialize(program, 32, 32, error));
        if (!target.valid || !pool || g_failures) return;
        std::uint64_t first = 0, first_tick = 0, last_tick = 0;
        for (std::uint64_t tick = 1; tick <= 80 && !last_tick; ++tick) {
            auto input = observation(tick, Event::Open, 0xabcddcba);
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.flags |= HyprimateWindowOpenEnabled;
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, *values, step, error));
            auto frame = worker_frame(input);
            frame.event = Event::Open;
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            CHECK(status != WindowProjectStatus::Error && status != WindowProjectStatus::Complete);
            CHECK(instance.authorize_worker_window(tick, *pool, error));
            if (status == WindowProjectStatus::Staged) {
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                const auto serial = instance.window_worker_serial(false);
                if (!first) {
                    first = serial;
                    first_tick = tick;
                    CHECK(pixel_is(
                        target.pixel(10, 16), {255, 0, 0, 255}, "first Open checkpoint pixels"));
                    CHECK(first == 1);
                    CHECK(instance.note_owner_draw(first, 1, 1));
                    CHECK(instance.confirm_presented(
                        first, 1, 1, PresentationProvenance::BestEffort));
                } else if (serial > first)
                    last_tick = tick;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        CHECK(first == 1 && last_tick != 0);
        if (!last_tick) return;
        CHECK(pixel_is(target.pixel(10, 16), {0, 0, 0, 0}, "newer Open has different geometry"));
        CHECK(instance.select_continuation() == first);
        CHECK(instance.suspend_window_worker_for_drawn_close(first));
        auto input = observation(last_tick + 1, Event::Close, 0xabcddcba);
        input.previous_event = HyprimateOpen;
        input.flags |= HyprimateWindowDying;
        HyprimateWindowStepResultV1 step{};
        CHECK(instance.observe_window(input, bank(0.F, 0.F, 1.F), step, error));
        auto frame = worker_frame(input);
        frame.event = Event::Close;
        input.phase = HyprimateWindowProject;
        input.delta_s = 0;
        CHECK(instance.project_worker_window(input, frame, error) == WindowProjectStatus::Awaiting);
        CHECK(instance.authorize_worker_window(input.tick, *pool, error));
        target.fill(OLD_PIXEL);
        const auto uploads = upload_probe::calls;
        CHECK(render(instance, source, target, WindowDrawMode::Replay, first_tick, error));
        CHECK(upload_probe::calls == uploads + 2);
        CHECK(instance.window_worker_serial(false) == first);
        CHECK(pixel_is(target.pixel(10, 16),
            {255, 0, 0, 255},
            "accepted Open checkpoint geometry is restored"));
        const auto restoredUploads = upload_probe::calls;
        CHECK(render(instance, source, target, WindowDrawMode::Replay, first_tick, error));
        CHECK(upload_probe::calls == restoredUploads);
        bool close_drawn = false;
        for (std::uint64_t tick = input.tick + 1; tick <= input.tick + 30 && !close_drawn; ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
            auto next = observation(tick, Event::Close, 0xabcddcba);
            next.previous_event = HyprimateOpen;
            next.flags |= HyprimateWindowDying;
            CHECK(instance.observe_window(next, bank(0.F, 0.F, 1.F), step, error));
            auto next_frame = worker_frame(next);
            next_frame.event = Event::Close;
            next.phase = HyprimateWindowProject;
            next.delta_s = 0;
            const auto status = instance.project_worker_window(next, next_frame, error);
            CHECK(status != WindowProjectStatus::Error && status != WindowProjectStatus::Complete);
            CHECK(instance.authorize_worker_window(tick, *pool, error));
            if (status == WindowProjectStatus::Staged) {
                // The first Close packet holds the worker fence until its owner
                // draw, so no queued Close advance can race these replay checks.
                const auto invocations = worker_invocations.load(std::memory_order_relaxed);
                CHECK(render(instance, source, target, WindowDrawMode::Replay, first_tick, error));
                CHECK(render(instance, source, target, WindowDrawMode::Replay, first_tick, error));
                CHECK(worker_invocations.load(std::memory_order_relaxed) == invocations);
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                CHECK(pixel_is(target.pixel(16, 16),
                    {0, 0, 255, 255},
                    "restored worker continues into Close"));
                close_drawn = true;
            }
        }
        CHECK(close_drawn);
    }

    void v3_checkpoint_pins_allow_open_progress(const std::string &wasm) {
        auto package = make_worker_package(wasm);
        package.events = {Event::Open, Event::Close};
        package.window_lifecycle->worker_version = 3;
        package.window_lifecycle->continue_open_to_close = true;
        package.window_lifecycle->presentation_checkpoints = 3;
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        std::string error;
        Program program;
        CHECK(program.initialize_window(std::move(package), *values, error, eglGetProcAddress));
        Instance instance;
        const SourceImage source;
        const TargetImage target(32, 32);
        const auto pool = make_window_worker_pool();
        CHECK(target.valid && pool && instance.initialize(program, 32, 32, error));
        if (!target.valid || !pool || g_failures) return;
        std::uint64_t last_serial = 0, draws = 0;
        for (std::uint64_t tick = 1; tick <= 40 && draws < 5; ++tick) {
            auto input = observation(tick, Event::Open, 0xabcddcba);
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.flags |= HyprimateWindowOpenEnabled;
            input.event_elapsed_s = 0;
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, *values, step, error));
            auto frame = worker_frame(input);
            frame.event = Event::Open;
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            const auto status = instance.project_worker_window(input, frame, error);
            CHECK(status != WindowProjectStatus::Error && status != WindowProjectStatus::Complete);
            CHECK(instance.authorize_worker_window(tick, *pool, error));
            if (status == WindowProjectStatus::Staged) {
                CHECK(render(instance, source, target, WindowDrawMode::Owner, tick, error));
                const auto serial = instance.window_worker_serial(false);
                CHECK(serial > last_serial);
                CHECK(instance.note_owner_draw(serial, 1, tick));
                CHECK(instance.confirm_presented(
                    serial, 1, tick, PresentationProvenance::BestEffort));
                CHECK(instance.select_continuation() == serial);
                last_serial = serial;
                ++draws;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{3});
        }
        CHECK(draws == 5);
    }

    void lifecycle_blur_replay(const std::string &wasm) {
        SourceImage shape_source;
        shape_source.set({197, 9, 23, 0});
        for (const auto &[closeBlur, sourceKind] :
            std::array{std::pair{WindowCloseBlur::Posed, WindowBlurSource::Shape},
                std::pair{WindowCloseBlur::Posed, WindowBlurSource::WindowAlpha},
                std::pair{WindowCloseBlur::NativeUnwarped, WindowBlurSource::Shape},
                std::pair{WindowCloseBlur::NativeUnwarped, WindowBlurSource::WindowAlpha}}) {
            auto package = make_package(wasm);
            package.blur_mask = true;
            package.window_lifecycle->blur_source = sourceKind;
            package.window_lifecycle->close_blur = closeBlur;
            package.passes.back().fragment = sourceKind == WindowBlurSource::Shape ? R"(
                in highp vec4 vertex_tint;
                layout(location=0) out vec4 color;
                void main() {
                    vec4 s = hypr_sample_source(hypr_uv);
                    color = (hypr_blur_mask ? vec4(s.r) : s) * vertex_tint;
                }
            )"
                                                                                   : R"(
                in highp vec4 vertex_tint;
                layout(location=0) out vec4 color;
                void main() {
                    vec4 s = hypr_sample_source(hypr_uv);
                    color = (hypr_blur_mask ? vec4(hypr_event == 1 ? s.r : s.a) : s) * vertex_tint;
                }
            )";
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) continue;
            std::string error;
            Program program;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            if (!prepared) std::fprintf(stderr, "prepare lifecycle blur: %s\n", error.c_str());
            CHECK(prepared);
            if (!prepared) continue;
            Instance instance;
            CHECK(instance.initialize(program, 32, 32, error));
            const SourceImage source;
            source.set({40, 20, 10, 128});
            const TargetImage target(32, 32);
            CHECK(target.valid);
            CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
            auto matte = target.target;
            matte.blur_mask = true;
            CHECK(!instance.render_window(source.source, matte, WindowDrawMode::Owner, 1, error));
            CHECK(instance.window_pose(WindowPoseSelection::Committed) == nullptr);
            CHECK(render(instance, source, target, WindowDrawMode::Owner, 1, error));
            CHECK(pixel_is(
                target.pixel(8, 16), {40, 20, 10, 128}, "lifecycle color source unchanged"));
            const auto stats = instance.statistics();
            const auto guest = instance.wasm_statistics();
            CHECK(instance.render_window(source.source, matte, WindowDrawMode::Replay, 1, error));
            const auto value = sourceKind == WindowBlurSource::Shape ? 40 : 128;
            CHECK(pixel_is(target.pixel(8, 16),
                {static_cast<std::uint8_t>(value),
                    static_cast<std::uint8_t>(value),
                    static_cast<std::uint8_t>(value),
                    static_cast<std::uint8_t>(value)},
                "lifecycle matte uses declared source channel"));
            CHECK(instance.statistics().upload_bytes == stats.upload_bytes);
            CHECK(instance.wasm_statistics().host_calls == guest.host_calls);
            CHECK(!instance.render_window(source.source, matte, WindowDrawMode::Replay, 2, error));
            auto invalid_source = source.source;
            invalid_source.snapshot_sampling = IsolatedSnapshotSampling{
                .backing_size = {1, 1}, .crop_origin = {0, 0}, .presentation = {0, 0, 1, 1}};
            CHECK(!instance.render_window(invalid_source, matte, WindowDrawMode::Replay, 1, error));
            auto public_matte = matte;
            public_matte.framebuffer = 0;
            public_matte.texture = 0;
            CHECK(!instance.render_window(
                source.source, public_matte, WindowDrawMode::Replay, 1, error));
            CHECK(render(instance, source, target, WindowDrawMode::Replay, 1, error));
            CHECK(pixel_is(target.pixel(8, 16), {40, 20, 10, 128}, "color survives matte replay"));
            auto close = observation(2, Event::Close);
            close.previous_event = HyprimateOpen;
            close.flags |= HyprimateWindowDying | HyprimateWindowEventEntry;
            if (observe_project(instance, close, *values, error)) {
                CHECK(render(instance, source, target, WindowDrawMode::Owner, 2, error));
                CHECK(pixel_is(target.pixel(16, 16),
                    {40, 20, 10, 128},
                    "close color is independent of blur policy"));
                if (closeBlur == WindowCloseBlur::Posed) {
                    CHECK(instance.render_window(
                        source.source, matte, WindowDrawMode::Replay, 2, error));
                    CHECK(pixel_is(
                        target.pixel(16, 16), {40, 40, 40, 40}, "posed close replays its mask"));
                } else {
                    CHECK(!instance.render_window(
                        source.source, matte, WindowDrawMode::Replay, 2, error));
                    const TargetImage deniedMatte(32, 32);
                    const WindowMatteTarget request{deniedMatte.target.framebuffer,
                        deniedMatte.target.texture,
                        sourceKind == WindowBlurSource::Shape ? &shape_source.source : nullptr};
                    const auto before = instance.statistics().render_passes;
                    target.fill(OLD_PIXEL);
                    deniedMatte.fill(OLD_PIXEL);
                    CHECK(!instance.render_window_pair(
                        source.source, target.target, WindowDrawMode::Replay, 2, &request, error));
                    CHECK(instance.statistics().render_passes == before);
                    CHECK(pixel_is(target.pixel(16, 16),
                        OLD_PIXEL,
                        "native-unwarped pair denial leaves color untouched"));
                    CHECK(pixel_is(deniedMatte.pixel(16, 16),
                        OLD_PIXEL,
                        "native-unwarped pair denial leaves matte untouched"));
                }
            }
        }
    }
    void lifecycle_blur_pair_pose(const std::string &wasm) {
        for (const float scale : {1.F, 1.25F}) {
            const unsigned extent = static_cast<unsigned>(32.F * scale);
            const bool statefulPair = scale > 1.F;
            auto package = make_package(wasm);
            package.blur_mask = true;
            if (statefulPair) {
                Texture pair_history;
                pair_history.name = "pair_history";
                pair_history.ping_pong = true;
                package.textures.push_back(pair_history);
                Pass pair_update;
                pair_update.name = "pair_history_update";
                pair_update.phase = Phase::Update;
                pair_update.vertex = default_vertex();
                pair_update.fragment = R"(
                    layout(location = 0) out highp vec4 color;
                    void main() { color = vec4(0.25); }
                )";
                pair_update.outputs = {Ref{ResourceKind::Texture, 0, Side::Write}};
                pair_update.clear = false;
                package.passes.insert(package.passes.end() - 1, std::move(pair_update));
            }
            package.passes.back().vertex = R"(
                in highp vec2 position;
                in highp vec4 vertex_color;
                out highp vec2 hypr_uv;
                out highp vec4 vertex_tint;
                void main() {
                    vec2 warped = position;
                    warped.x += 0.24 * position.y;
                    gl_Position = vec4(warped, 0.0, 1.0);
                    hypr_uv = position * 0.5 + 0.5;
                    vertex_tint = vertex_color;
                }
            )";
            package.passes.back().fragment = R"(
                in highp vec4 vertex_tint;
                layout(location = 0) out highp vec4 color;
                void main() {
                    if (hypr_event == 1 && hypr_elapsed >= hypr_duration) {
                        color = vec4(0.0);
                        return;
                    }
                    vec4 sampled = hypr_sample_source(hypr_uv);
                    color = hypr_blur_mask ? vec4(sampled.r)
                        : (abs(hypr_uv.y - 0.5) < 0.06 ? vec4(0.0) : sampled * vertex_tint);
                }
            )";
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) continue;
            std::string error;
            Program program;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            if (!prepared)
                std::fprintf(stderr, "prepare paired lifecycle blur: %s\n", error.c_str());
            CHECK(prepared);
            if (!prepared) continue;
            Instance instance;
            CHECK(instance.initialize(program, extent, extent, error));
            instance.profile_wasm(true);
            SourceImage color_source;
            color_source.set({88, 36, 20, 96});
            const SourceImage shapeSource;
            shapeSource.set({197, 9, 23, 0});
            TargetImage color(extent, extent), matte(extent, extent);
            CHECK(color.valid && matte.valid);
            if (!color.valid || !matte.valid) continue;
            const WindowMatteTarget pairMatte{
                matte.target.framebuffer, matte.target.texture, &shapeSource.source};
            const auto inputFor = [&](std::uint64_t tick, Event event, std::array<double, 4> body) {
                auto input = observation(tick, event, ACQUISITION_SEED, EVENT_SEED, 32, 32);
                input.scale = scale;
                const auto assign = [&](double *to) { std::copy(body.begin(), body.end(), to); };
                assign(input.body);
                assign(input.goal_body);
                if (tick > 1) {
                    assign(input.motion_from_body);
                    assign(input.motion_body);
                }
                input.flags |= HyprimateWindowPointerValid;
                if (event == Event::Close)
                    input.flags |= HyprimateWindowDying | HyprimateWindowEventEntry;
                return input;
            };
            const auto rasterPair = [&](WindowDrawMode mode, std::uint64_t tick) {
                return instance.render_window_pair(
                    color_source.source, color.target, mode, tick, &pairMatte, error);
            };

            // The high-contrast backdrop below belongs only to this CPU oracle;
            // neither it nor a native compositor receipt is supplied to GLES.
            std::fprintf(stderr,
                "paired blur oracle scale %.2f: synthetic alternating backdrop only; "
                "no physical native receipt is read\n",
                scale);
            const auto red = bank(1.F, 0.F, 0.F);
            CHECK(observe_project(
                instance, inputFor(1, Event::Open, {4.0, 4.0, 24.0, 24.0}), red, error));
            // An opted-in package incurs only a color raster without a host request.
            matte.fill(OLD_PIXEL);
            const auto renderCount = instance.statistics().render_passes;
            CHECK(instance.render_window_pair(
                color_source.source, color.target, WindowDrawMode::Owner, 1, nullptr, error));
            CHECK(instance.statistics().render_passes == renderCount + 1);
            CHECK(pixel_is(matte.pixel(8, 8), OLD_PIXEL, "unrequested matte is untouched"));
            const auto colorUploads = instance.statistics().upload_bytes;
            const auto colorCalls = instance.wasm_statistics().host_calls;
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            CHECK(rasterPair(WindowDrawMode::Replay, 1));
            CHECK(instance.statistics().render_passes == renderCount + 3);
            CHECK(instance.statistics().upload_bytes == colorUploads);
            CHECK(instance.wasm_statistics().host_calls == colorCalls);

            const auto initialStats = instance.statistics();
            const auto initialGuest = instance.wasm_statistics();
            const auto replayGhostX = std::min(extent - 1, static_cast<unsigned>(8.0 * scale));
            const auto replayGhostY = std::min(extent - 1, static_cast<unsigned>(16.0 * scale));
            CHECK(
                matte.pixel(static_cast<int>(replayGhostX), static_cast<int>(replayGhostY))[0] > 8);
            const auto close = inputFor(2, Event::Close, {11.0, 8.0, 16.0, 19.0});
            CHECK(observe_project(instance, close, bank(0.F, 1.F, 0.F), error));
            const auto pendingClose = instance.window_pose(WindowPoseSelection::Staged);
            CHECK(pendingClose && pendingClose->tick == 2);
            // The retained Close source is a different lease. Neither the old
            // mapped pose nor the staged Close is authorized for mask replay.
            const auto stagedPasses = instance.statistics().render_passes;
            const auto stagedGuest = instance.wasm_statistics();
            const unsigned stagedUploads = upload_probe::calls;
            CHECK(!rasterPair(WindowDrawMode::Replay, 1));
            CHECK(!rasterPair(WindowDrawMode::Replay, 2));
            CHECK(instance.statistics().render_passes == stagedPasses);
            CHECK(instance.window_pose(WindowPoseSelection::Staged) == pendingClose);
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            CHECK(rasterPair(WindowDrawMode::Owner, 2));
            const auto committedClose = instance.window_pose(WindowPoseSelection::Committed);
            CHECK(committedClose && committedClose->tick == 2 &&
                  committedClose->frame.event == Event::Close);
            CHECK(instance.statistics().upload_bytes > initialStats.upload_bytes);
            CHECK(instance.wasm_statistics().host_calls > initialGuest.host_calls);
            CHECK(instance.wasm_statistics().host_calls == stagedGuest.host_calls);
            CHECK(upload_probe::calls == stagedUploads + 2);

            std::array<unsigned, 4> color_bounds{extent, extent, 0, 0};
            std::array<unsigned, 4> matte_bounds{extent, extent, 0, 0};
            std::size_t covered = 0, shape_covered = 0, glass_pixels = 0;
            std::size_t non_rectangular = 0;
            for (unsigned y = 0; y < extent; ++y) {
                for (unsigned x = 0; x < extent; ++x) {
                    const auto c = color.pixel(static_cast<int>(x), static_cast<int>(y));
                    const auto m = matte.pixel(static_cast<int>(x), static_cast<int>(y));
                    const bool cCovered = c[3] > 8;
                    const bool mCovered = m[0] > 8;
                    CHECK(!cCovered || mCovered);
                    if (mCovered && !cCovered) {
                        CHECK(std::abs(static_cast<double>(y) + .5 - extent / 2.0) < extent * .065);
                        ++glass_pixels;
                    }
                    if (cCovered) {
                        ++covered;
                        color_bounds[0] = std::min(color_bounds[0], x);
                        color_bounds[1] = std::min(color_bounds[1], y);
                        color_bounds[2] = std::max(color_bounds[2], x);
                        color_bounds[3] = std::max(color_bounds[3], y);
                    }
                    if (mCovered) {
                        ++shape_covered;
                        matte_bounds[0] = std::min(matte_bounds[0], x);
                        matte_bounds[1] = std::min(matte_bounds[1], y);
                        matte_bounds[2] = std::max(matte_bounds[2], x);
                        matte_bounds[3] = std::max(matte_bounds[3], y);
                    }
                    const double ny = 2 * (static_cast<double>(y) + .5) / extent - 1;
                    const double nx = 2 * (static_cast<double>(x) + .5) / extent - 1 - .24 * ny;
                    const double margin = 2.0 / extent;
                    if (std::abs(nx) > .4 + margin || std::abs(ny) > .6 + margin) {
                        CHECK(c == Pixel{} && m == Pixel{});
                    } else if (std::abs(nx) < .4 - margin && std::abs(ny) < .6 - margin) {
                        CHECK(mCovered);
                    }
                }
            }
            for (unsigned y = color_bounds[1] + 1; y < color_bounds[3]; ++y) {
                for (unsigned x = color_bounds[0] + 1; x < color_bounds[2]; ++x) {
                    if ((x + y) % 7 == 0 &&
                        color.pixel(static_cast<int>(x), static_cast<int>(y))[3] == 0)
                        ++non_rectangular;
                }
            }
            CHECK(covered > 0 && glass_pixels > 0 && shape_covered == covered + glass_pixels);
            CHECK(color_bounds == matte_bounds);
            CHECK(non_rectangular > 0);

            // The backdrop is deterministic, alternating high/low contrast. The
            // test oracle applies synthetic reduced contrast through the matte;
            // production only produced the color and shape attachments above.
            const auto backdrop = [](unsigned x, unsigned y) {
                const std::uint8_t value = ((x + y) & 1U) ? 232 : 24;
                return Pixel{value, value, value, 255};
            };
            const auto centerX = (color_bounds[0] + color_bounds[2]) / 2;
            const auto centerY = (color_bounds[1] + color_bounds[3]) / 2;
            const auto glass = color.pixel(static_cast<int>(centerX), static_cast<int>(centerY));
            const auto shape = matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY));
            const auto background = backdrop(centerX, centerY);
            const auto syntheticBlur =
                static_cast<std::uint8_t>((unsigned(backdrop(centerX, centerY)[0]) +
                                              unsigned(backdrop(centerX + 1, centerY)[0])) /
                                          2);
            const auto composed = static_cast<std::uint8_t>(
                (unsigned(shape[0]) * syntheticBlur + unsigned(255 - shape[0]) * background[0]) /
                255);
            CHECK(pixel_is(glass, {0, 0, 0, 0}, "transparent glass has only blur coverage"));
            CHECK(std::abs(static_cast<int>(composed) - static_cast<int>(background[0])) > 20);
            CHECK(std::abs(static_cast<int>(composed) - static_cast<int>(syntheticBlur)) > 18 &&
                  std::abs(static_cast<int>(composed) - static_cast<int>(syntheticBlur)) < 30);
            const auto oldX = std::min(extent - 1, static_cast<unsigned>(8.0 * scale));
            const auto oldY = std::min(extent - 1, static_cast<unsigned>(16.0 * scale));
            CHECK(pixel_is(color.pixel(static_cast<int>(oldX), static_cast<int>(oldY)),
                {0, 0, 0, 0},
                "Close raster erases the earlier ghost footprint"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(oldX), static_cast<int>(oldY)),
                {0, 0, 0, 0},
                "Close matte erases the earlier ghost footprint"));

            const TargetImage mappedColorImage(2, 2);
            const TargetImage mappedShapeImage(2, 2);
            CHECK(mappedColorImage.valid && mappedShapeImage.valid);
            if (!mappedColorImage.valid || !mappedShapeImage.valid) continue;
            mappedColorImage.fill({29, 71, 133, 241});
            mappedShapeImage.fill({197, 9, 23, 0});
            const IsolatedSnapshotSampling mappedSampling{
                .backing_size = {2, 2}, .crop_origin = {0, 0}, .presentation = {0, 0, 2, 2}};
            Source mapped_color, mapped_shape;
            mapped_color.texture = mappedColorImage.target.texture;
            mapped_color.width = mappedColorImage.target.width;
            mapped_color.height = mappedColorImage.target.height;
            mapped_color.snapshot_sampling = mappedSampling;
            mapped_shape.texture = mappedShapeImage.target.texture;
            mapped_shape.width = mappedShapeImage.target.width;
            mapped_shape.height = mappedShapeImage.target.height;
            mapped_shape.snapshot_sampling = mappedSampling;
            const WindowMatteTarget mappedRequest{
                matte.target.framebuffer, matte.target.texture, &mapped_shape};

            // Matching crop metadata is still denied for a committed Close.
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            const auto closePairPasses = instance.statistics().render_passes;
            CHECK(!instance.render_window_pair(
                mapped_color, color.target, WindowDrawMode::Replay, 2, &mappedRequest, error));
            CHECK(instance.statistics().render_passes == closePairPasses);
            CHECK(pixel_is(color.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "mapped snapshot stays denied for Close color"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "mapped snapshot stays denied for Close matte"));

            // A live mapped pose accepts an exact color/shape sampling lease.
            Instance mapped_instance;
            CHECK(mapped_instance.initialize(program, extent, extent, error));
            if (!observe_project(
                    mapped_instance, inputFor(1, Event::Open, {4.0, 4.0, 24.0, 24.0}), red, error))
                continue;
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            CHECK(mapped_instance.render_window_pair(
                mapped_color, color.target, WindowDrawMode::Owner, 1, &mappedRequest, error));
            CHECK(pixel_is(
                matte.pixel(static_cast<int>(replayGhostX), static_cast<int>(replayGhostY)),
                {197, 197, 197, 197},
                "matching isolated metadata pairs on a mapped Open pose"));
            auto mismatched_shape = mapped_shape;
            mismatched_shape.snapshot_sampling->crop_origin[0] = 1;
            const WindowMatteTarget mismatchedRequest{
                matte.target.framebuffer, matte.target.texture, &mismatched_shape};
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            const auto mappedPairPasses = mapped_instance.statistics().render_passes;
            CHECK(!mapped_instance.render_window_pair(
                mapped_color, color.target, WindowDrawMode::Replay, 1, &mismatchedRequest, error));
            CHECK(mapped_instance.statistics().render_passes == mappedPairPasses);
            CHECK(pixel_is(color.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "mismatched isolated shape crop denies color pair"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "mismatched isolated shape crop leaves matte untouched"));

            auto invalid_source = color_source.source;
            invalid_source.snapshot_sampling = IsolatedSnapshotSampling{
                .backing_size = {1, 1}, .crop_origin = {0, 0}, .presentation = {0, 0, 1, 1}};
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            CHECK(!instance.render_window_pair(
                invalid_source, color.target, WindowDrawMode::Replay, 2, &pairMatte, error));
            CHECK(pixel_is(color.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "combined snapshot lease cannot be paired"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "denied combined snapshot leaves matte untouched"));
            CHECK(!instance.render_window_pair(
                color_source.source, color.target, WindowDrawMode::Replay, 3, &pairMatte, error));
            auto absent_shape = pairMatte;
            absent_shape.shape = nullptr;
            CHECK(!instance.render_window_pair(color_source.source,
                color.target,
                WindowDrawMode::Replay,
                2,
                &absent_shape,
                error));
            auto aliased_pair = pairMatte;
            aliased_pair.texture = color.target.texture;
            CHECK(!instance.render_window_pair(color_source.source,
                color.target,
                WindowDrawMode::Replay,
                2,
                &aliased_pair,
                error));
            CHECK(pixel_is(color.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "aliased private pair cannot be presented"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "aliased pair denial leaves matte untouched"));
            CHECK(pixel_is(color.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "denied stale or absent pair leaves color unpresented"));
            CHECK(pixel_is(matte.pixel(static_cast<int>(centerX), static_cast<int>(centerY)),
                OLD_PIXEL,
                "denied stale or absent pair leaves matte unpresented"));

            // Rasterize the terminal pose into already occupied attachments.
            // Missing either clear would leave the underlying checkerboard altered.
            auto finished = inputFor(3, Event::Close, {11.0, 8.0, 16.0, 19.0});
            finished.event_elapsed_s = finished.requested_duration_s;
            finished.previous_event = HyprimateClose;
            CHECK(observe_project(instance, finished, bank(0.F, 1.F, 0.F), error));
            color.target.private_clip =
                Clip{0, 0, static_cast<GLsizei>(extent / 2), static_cast<GLsizei>(extent)};
            CHECK(rasterPair(WindowDrawMode::Owner, 3));
            for (unsigned y = 0; y < extent; ++y)
                for (unsigned x = 0; x < extent; ++x) {
                    CHECK(color.pixel(static_cast<int>(x), static_cast<int>(y)) == Pixel{});
                    CHECK(matte.pixel(static_cast<int>(x), static_cast<int>(y)) == Pixel{});
                }

            instance.release();
            CHECK(!rasterPair(WindowDrawMode::Replay, 3));

            // A late matte error follows a visibly different color raster. The
            // owner is retired rather than replaying its now-hidden GPU geometry.
            Instance failure_instance;
            const bool initialized = failure_instance.initialize(program, extent, extent, error);
            CHECK(initialized);
            if (!initialized) continue;
            color.target.private_clip.reset();
            if (!observe_project(
                    failure_instance, inputFor(1, Event::Open, {4.0, 4.0, 24.0, 24.0}), red, error))
                continue;
            CHECK(failure_instance.render_window_pair(
                color_source.source, color.target, WindowDrawMode::Owner, 1, &pairMatte, error));
            const auto committedBefore =
                failure_instance.window_pose(WindowPoseSelection::Committed);
            CHECK(committedBefore && committedBefore->tick == 1);
            if (!committedBefore) continue;
            const auto committedBeforeTick = committedBefore->tick;
            const auto sampleY = static_cast<int>(12.0 * scale);
            unsigned old_left = extent;
            for (unsigned x = 0; x < extent; ++x)
                if (color.pixel(static_cast<int>(x), sampleY)[3] > 8) {
                    old_left = x;
                    break;
                }
            CHECK(old_left < extent);
            if (!observe_project(failure_instance,
                    inputFor(2, Event::Move, {6.0, 7.0, 20.0, 18.0}),
                    bank(0.F, 0.F, 1.F),
                    error))
                continue;
            const auto pendingMove = failure_instance.window_pose(WindowPoseSelection::Staged);
            CHECK(pendingMove && pendingMove->tick == 2);
            draw_probe::fail_on_framebuffer = static_cast<GLint>(matte.target.framebuffer);
            CHECK(!failure_instance.render_window_pair(
                color_source.source, color.target, WindowDrawMode::Owner, 2, &pairMatte, error));
            CHECK(draw_probe::fail_on_framebuffer == 0);
            draw_probe::fail_on_framebuffer = 0;
            unsigned new_left = extent;
            for (unsigned x = 0; x < extent; ++x)
                if (color.pixel(static_cast<int>(x), sampleY)[3] > 8) {
                    new_left = x;
                    break;
                }
            CHECK(new_left < extent && new_left > old_left);
            const auto committedAfter =
                failure_instance.window_pose(WindowPoseSelection::Committed);
            CHECK(!committedAfter || committedAfter->tick == committedBeforeTick);
            CHECK(failure_instance.take_window_handoff().bytes.empty());
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            const auto beforeHiddenReplayUploads = upload_probe::calls;
            const auto beforeHiddenReplayPasses = failure_instance.statistics().render_passes;
            CHECK(!failure_instance.render_window_pair(
                color_source.source, color.target, WindowDrawMode::Replay, 1, &pairMatte, error));
            CHECK(upload_probe::calls == beforeHiddenReplayUploads);
            CHECK(failure_instance.statistics().render_passes == beforeHiddenReplayPasses);
            CHECK(pixel_is(color.pixel(16, 16),
                OLD_PIXEL,
                "failed matte does not replay hidden new color geometry"));
            CHECK(pixel_is(matte.pixel(16, 16),
                OLD_PIXEL,
                "failed matte does not replay hidden new shape geometry"));
            failure_instance.release();
        }
    }

    void lifecycle_blur_worker_pair(const std::string &wasm, const std::string &normalized_wasm) {
        for (const auto &[workerVersion, normalized] :
            {std::pair{1U, false}, std::pair{3U, true}}) {
            struct WorkerGateRelease {
                void release() const noexcept {
                    worker_lane_gate.store(3, std::memory_order_release);
                    worker_lane_gate.notify_all();
                }
                ~WorkerGateRelease() {
                    release();
                }
            } const workerGate;
            const auto waitForWorkerGate = [&] {
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                while (worker_lane_gate.load(std::memory_order_acquire) != 2 &&
                       std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                const bool reached = worker_lane_gate.load(std::memory_order_acquire) == 2;
                CHECK(reached);
                return reached;
            };
            const auto &guest = normalized ? normalized_wasm : wasm;
            auto package = make_indexed_worker_package(guest);
            package.window_lifecycle->worker_version = workerVersion;
            package.window_lifecycle->worker_normalized = normalized;
            package.blur_mask = true;
            package.events = {Event::Move};
            if (normalized)
                package.window_lifecycle->motion_trigger = WindowMotionTrigger::Translation;
            package.window_lifecycle->blur_source.reset();
            package.window_lifecycle->close_blur.reset();
            package.passes.back().fragment = R"(
                in highp vec4 vertex_tint;
                layout(location = 0) out highp vec4 color;
                void main() {
                    vec4 sampled = hypr_sample_source(hypr_uv);
                    color = hypr_blur_mask ? vec4(sampled.r * vertex_tint.a)
                        : sampled * vertex_tint * tint * phase;
                }
            )";
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) continue;
            Program program;
            std::string error;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            if (!prepared)
                std::fprintf(stderr,
                    "prepare worker blur pair v%u normalized=%d: %s\n",
                    workerVersion,
                    normalized ? 1 : 0,
                    error.c_str());
            CHECK(prepared);
            if (!prepared) continue;
            const auto pool = normalized ? std::make_shared<hyprimate::wasm::WindowWorkerPool>(
                                               1, WORKER_TEST_HOOKS)
                                         : make_window_worker_pool();
            CHECK(pool != nullptr);
            if (!pool) continue;
            Instance instance;
            SourceImage color_source, shape_source;
            color_source.set({17, 83, 191, 223});
            shape_source.set({197, 9, 23, 0});
            TargetImage color(32, 32), matte(32, 32);
            CHECK(color.valid && matte.valid && instance.initialize(program, 32, 32, error));
            if (!color.valid || !matte.valid || g_failures) continue;
            instance.profile_wasm(true);
            const WindowMatteTarget pairMatte{
                matte.target.framebuffer, matte.target.texture, &shape_source.source};
            const auto rasterPair = [&](WindowDrawMode mode, std::uint64_t expected_tick) {
                return instance.render_window_pair(
                    color_source.source, color.target, mode, expected_tick, &pairMatte, error);
            };

            constexpr std::uint64_t seed = INDEXED_U16_SEED;
            std::uint64_t tick = 1;
            if (normalized) {
                auto input = worker_observation(tick, seed);
                input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                CHECK(project_worker(instance, input, *values, error) ==
                      WindowProjectStatus::Awaiting);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                auto status = WindowProjectStatus::Awaiting;
                for (unsigned poll = 0; poll < 30; ++poll) {
                    ++tick;
                    input = worker_observation(tick, seed);
                    input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                    status = project_worker(instance, input, *values, error);
                    CHECK(status != WindowProjectStatus::Error &&
                          status != WindowProjectStatus::Complete);
                    if (status == WindowProjectStatus::Staged) break;
                    CHECK(status == WindowProjectStatus::Awaiting ||
                          status == WindowProjectStatus::Committed);
                    if (status == WindowProjectStatus::Error ||
                        status == WindowProjectStatus::Complete)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                CHECK(status == WindowProjectStatus::Staged);
            } else {
                CHECK(project_worker(instance, worker_observation(tick, seed), *values, error) ==
                      WindowProjectStatus::Awaiting);
                CHECK(instance.authorize_worker_window(tick, *pool, error));
                CHECK(wait_for_worker_frame(instance, *values, error, seed, tick, 1));
            }
            const auto staged = instance.window_pose(WindowPoseSelection::Staged);
            CHECK(staged && staged->tick == tick && staged->frame.tick == 1);
            if (!staged) continue;

            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            const auto unownedUploads = upload_probe::calls;
            const auto unownedDraws = draw_probe::indexed_calls;
            const auto unownedPasses = instance.statistics().render_passes;
            CHECK(!rasterPair(WindowDrawMode::Owner, tick));
            CHECK(upload_probe::calls == unownedUploads);
            CHECK(draw_probe::indexed_calls == unownedDraws);
            CHECK(instance.statistics().render_passes == unownedPasses);
            CHECK(pixel_is(
                color.pixel(16, 16), OLD_PIXEL, "unowned worker pair preserves color target"));
            CHECK(pixel_is(
                matte.pixel(16, 16), OLD_PIXEL, "unowned worker pair preserves matte target"));

            if (normalized) {
                worker_lane_gate.store(1, std::memory_order_release);
                const bool authorized = instance.authorize_worker_window(tick, *pool, error);
                CHECK(authorized);
                if (!authorized || !waitForWorkerGate()) continue;
            } else {
                CHECK(instance.authorize_worker_window(tick, *pool, error));
            }
            const auto ownerUploads = upload_probe::calls;
            const auto ownerDraws = draw_probe::indexed_calls;
            const auto ownerGuestCalls = instance.wasm_statistics().host_calls;
            CHECK(rasterPair(WindowDrawMode::Owner, tick));
            CHECK(upload_probe::calls == ownerUploads + 3);
            CHECK(draw_probe::indexed_calls == ownerDraws + 2);
            CHECK(instance.wasm_statistics().host_calls == ownerGuestCalls);
            const auto committed = instance.window_pose(WindowPoseSelection::Committed);
            CHECK(committed && committed->tick == tick && committed->frame.tick == 1);
            if (!committed) continue;
            auto committed_tick = committed->tick;
            auto committed_frame_tick = committed->frame.tick;
            CHECK(pixel_is(matte.pixel(16, 16),
                {197, 197, 197, 197},
                "worker matte uses host shape red, not client color or alpha"));
            CHECK(color.pixel(16, 16)[0] != 197);

            if (normalized) {
                color.fill(OLD_PIXEL);
                matte.fill(OLD_PIXEL);
                const auto replayUploadsValue = upload_probe::calls;
                const auto replayDraws = draw_probe::indexed_calls;
                const auto replayPasses = instance.statistics().render_passes;
                CHECK(!rasterPair(WindowDrawMode::Replay, committed_tick));
                CHECK(upload_probe::calls == replayUploadsValue);
                CHECK(draw_probe::indexed_calls == replayDraws);
                CHECK(instance.statistics().render_passes == replayPasses);
                CHECK(pixel_is(color.pixel(16, 16),
                    OLD_PIXEL,
                    "normalized worker rejects arbitrary committed replay"));
                CHECK(pixel_is(matte.pixel(16, 16),
                    OLD_PIXEL,
                    "normalized worker replay denial preserves matte"));

                bool held_pair_drawn = false;
                for (unsigned attempt = 0; attempt < 4; ++attempt) {
                    const auto currentTick = tick + 1;
                    auto held = worker_observation(currentTick, seed);
                    held.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                    held.flags |= HyprimateWindowMoveHeld;
                    held.motion_flags = 0;
                    std::fill(
                        std::begin(held.motion_from_body), std::end(held.motion_from_body), 0);
                    std::fill(std::begin(held.motion_from_capture),
                        std::end(held.motion_from_capture),
                        0);
                    std::fill(std::begin(held.motion_body), std::end(held.motion_body), 0);
                    std::fill(std::begin(held.motion_capture), std::end(held.motion_capture), 0);
                    const auto status = project_worker(instance, held, *values, error);
                    CHECK(status == WindowProjectStatus::Staged ||
                          status == WindowProjectStatus::Committed);
                    if (status != WindowProjectStatus::Staged &&
                        status != WindowProjectStatus::Committed)
                        break;
                    if (status == WindowProjectStatus::Staged) {
                        const auto nextStage = instance.window_pose(WindowPoseSelection::Staged);
                        CHECK(nextStage && nextStage->tick == currentTick &&
                              nextStage->frame.tick == 1);
                        if (!nextStage) break;
                        const bool authorized =
                            instance.authorize_worker_window(currentTick, *pool, error);
                        CHECK(authorized);
                        if (!authorized) break;
                        color.fill(OLD_PIXEL);
                        matte.fill(OLD_PIXEL);
                        const auto uploads = upload_probe::calls;
                        const auto draws = draw_probe::indexed_calls;
                        const auto guestCalls = instance.wasm_statistics().host_calls;
                        CHECK(rasterPair(WindowDrawMode::Owner, currentTick));
                        CHECK(upload_probe::calls == uploads + 3);
                        CHECK(draw_probe::indexed_calls == draws + 2);
                        CHECK(instance.wasm_statistics().host_calls == guestCalls);
                        CHECK(pixel_is(matte.pixel(16, 16),
                            {197, 197, 197, 197},
                            "new normalized stage still uses host shape red"));
                        const auto nextCommitted =
                            instance.window_pose(WindowPoseSelection::Committed);
                        CHECK(nextCommitted && nextCommitted->tick == currentTick &&
                              nextCommitted->frame.tick == 1);
                        if (!nextCommitted) break;
                        committed_tick = nextCommitted->tick;
                        committed_frame_tick = nextCommitted->frame.tick;
                        tick = currentTick;
                        continue;
                    }

                    CHECK(currentTick > committed_tick);
                    const bool authorized =
                        instance.authorize_worker_window(currentTick, *pool, error);
                    CHECK(authorized);
                    if (!authorized) break;
                    color.fill(OLD_PIXEL);
                    matte.fill(OLD_PIXEL);
                    const auto heldUploads = upload_probe::calls;
                    const auto heldDraws = draw_probe::indexed_calls;
                    const auto heldGuestCalls = instance.wasm_statistics().host_calls;
                    CHECK(rasterPair(WindowDrawMode::Owner, currentTick));
                    CHECK(upload_probe::calls == heldUploads);
                    CHECK(draw_probe::indexed_calls == heldDraws + 2);
                    CHECK(instance.wasm_statistics().host_calls == heldGuestCalls);
                    const auto heldCommit = instance.window_pose(WindowPoseSelection::Committed);
                    CHECK(heldCommit && heldCommit->tick == committed_tick &&
                          heldCommit->frame.tick == committed_frame_tick);
                    CHECK(pixel_is(matte.pixel(16, 16),
                        {197, 197, 197, 197},
                        "held normalized pose pairs at current owner tick"));
                    tick = currentTick;
                    held_pair_drawn = true;
                    break;
                }
                CHECK(held_pair_drawn);
                workerGate.release();
            } else {
                color.fill(OLD_PIXEL);
                matte.fill(OLD_PIXEL);
                const auto replayUploadsValue = upload_probe::calls;
                const auto replayDraws = draw_probe::indexed_calls;
                const auto replayGuestCalls = instance.wasm_statistics().host_calls;
                CHECK(rasterPair(WindowDrawMode::Replay, committed_tick));
                CHECK(upload_probe::calls == replayUploadsValue);
                CHECK(draw_probe::indexed_calls == replayDraws + 2);
                CHECK(instance.wasm_statistics().host_calls == replayGuestCalls);
                CHECK(pixel_is(matte.pixel(16, 16),
                    {197, 197, 197, 197},
                    "worker committed replay preserves the exact host shape mask"));
                color.fill(OLD_PIXEL);
                matte.fill(OLD_PIXEL);
                const auto staleUploads = upload_probe::calls;
                const auto staleDraws = draw_probe::indexed_calls;
                CHECK(!rasterPair(WindowDrawMode::Replay, committed_tick + 1));
                CHECK(upload_probe::calls == staleUploads);
                CHECK(draw_probe::indexed_calls == staleDraws);
                CHECK(pixel_is(
                    color.pixel(16, 16), OLD_PIXEL, "stale worker replay leaves color untouched"));
                CHECK(pixel_is(
                    matte.pixel(16, 16), OLD_PIXEL, "stale worker replay leaves matte untouched"));
            }
            // A stale authorization revokes this instance; it is not retryable.
            color.fill(OLD_PIXEL);
            matte.fill(OLD_PIXEL);
            const auto revokedUploads = upload_probe::calls;
            const auto revokedDraws = draw_probe::indexed_calls;
            CHECK(!instance.authorize_worker_window(tick + 2, *pool, error));
            CHECK(!rasterPair(WindowDrawMode::Owner, tick));
            CHECK(upload_probe::calls == revokedUploads);
            CHECK(draw_probe::indexed_calls == revokedDraws);
            CHECK(pixel_is(color.pixel(16, 16), OLD_PIXEL, "revoked owner preserves color"));
            CHECK(pixel_is(matte.pixel(16, 16), OLD_PIXEL, "revoked owner preserves matte"));
        }
    }
    void lifecycle_output_layout(const std::string &wasm) {
        const auto exercise = [&](bool declared,
                                  Event event,
                                  const HyprimateWindowOutputLayoutV1 *layout,
                                  bool available,
                                  bool project = false,
                                  bool bypass = false) {
            auto package = make_package(wasm);
            package.events.push_back(Event::Resize);
            package.window_lifecycle->output_layout = declared;
            package.passes[0].cpu = "layout_begin";
            package.passes[1].cpu = "layout_observe";
            package.passes[2].cpu = "layout_project";
            const auto values = parameter_values(package);
            CHECK(values.has_value());
            if (!values) return;
            std::string error;
            Program program;
            const bool prepared =
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
            CHECK(prepared);
            if (!prepared) return;
            Instance instance;
            const bool initialized = instance.initialize(program, 32, 32, error);
            CHECK(initialized);
            if (!initialized) return;
            auto input = observation(1, event, available ? 99 : 1);
            if (bypass) input.flags |= HyprimateWindowWorkspaceBypass;
            HyprimateWindowStepResultV1 result{};
            const bool observed = layout ? instance.observe_window_with_output_layout(
                                               input, *values, result, error, *layout)
                                         : instance.observe_window(input, *values, result, error);
            if (!observed) std::fprintf(stderr, "layout observe: %s\n", error.c_str());
            CHECK(observed);
            if (!observed || !project) return;
            input.phase = HyprimateWindowProject;
            input.delta_s = 0;
            Frame frame{};
            frame.tick = input.tick;
            frame.seed = input.acquisition_seed;
            frame.event = event;
            frame.width = frame.height = 32;
            frame.scale = 1;
            frame.duration = 0.25F;
            CHECK(instance.project_window(input, frame, error));
        };
        HyprimateWindowOutputLayoutV1 good{};
        const double owner[]{-175, -40, 1920, 1080};
        const double second[]{1745, 60, 1280, 720};
        std::copy(std::begin(owner), std::end(owner), good.owner);
        std::copy(std::begin(owner), std::end(owner), good.boxes[0]);
        std::copy(std::begin(second), std::end(second), good.boxes[1]);
        good.count = 2;
        exercise(true, Event::Move, &good, true, true);
        exercise(true, Event::Resize, &good, true);
        exercise(false, Event::Move, &good, false);
        exercise(true, Event::Open, &good, false);
        exercise(true, Event::Move, &good, false, false, true);
        exercise(true, Event::Move, nullptr, false);
        auto invalid = good;
        invalid.count = HYPRIMATE_WINDOW_MAX_OUTPUTS + 1;
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.count = 0;
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.boxes[1][0] = std::numeric_limits<double>::quiet_NaN();
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.boxes[1][2] = 0;
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.owner[0] += 1;
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.boxes[2][0] = 1;
        exercise(true, Event::Move, &invalid, false);
        invalid = good;
        invalid.reserved = 1;
        exercise(true, Event::Move, &invalid, false);
    }

    void lifecycle_transient_resize(const std::string &wasm) {
        auto package = make_package(wasm);
        Texture scratch;
        scratch.name = "scratch";
        scratch.lifetime = Lifetime::Transient;
        package.textures.push_back(scratch);
        Pass raster;
        raster.name = "scratch_raster";
        raster.phase = Phase::Render;
        raster.vertex = package.passes.back().vertex;
        raster.mesh = 0;
        raster.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() { color = vec4(hypr_target_size / 255.0, vertex_tint.r * 0.001, 1.0); }
        )";
        raster.outputs = {{ResourceKind::Texture, 0, Side::Single}};
        raster.clear = true;
        auto &present = package.passes.back();
        present.vertex = default_vertex();
        present.mesh = -1;
        present.fragment = R"(
            uniform highp sampler2D scratch_input;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(scratch_input, hypr_uv); }
        )";
        present.inputs = {{"scratch_input", {ResourceKind::Texture, 0, Side::Single}}};
        package.passes.insert(package.passes.end() - 1, raster);
        const auto values = parameter_values(package);
        CHECK(values.has_value());
        if (!values) return;
        Program program;
        Instance instance;
        std::string error;
        const bool prepared =
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress);
        CHECK(prepared);
        if (!prepared) return;
        CHECK(instance.initialize(program, 32, 32, error));
        const SourceImage source;
        const TargetImage initial(32, 32);
        const TargetImage grown(48, 24);
        TargetImage shrunk(16, 20);
        CHECK(initial.valid && grown.valid && shrunk.valid);
        if (!initial.valid || !grown.valid || !shrunk.valid) return;
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(render(instance, source, initial, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(initial.pixel(8, 16), {32, 32, 0, 255}, "initial private extent"));
        CHECK(observe_project(instance,
            observation(2, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
            *values,
            error));
        const auto before = instance.statistics();
        CHECK(render(instance, source, grown, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            grown.pixel(12, 12), {32, 32, 0, 255}, "replay retains committed private extent"));
        CHECK(instance.statistics().allocations == before.allocations);
        texture_probe::fail_next = true;
        CHECK(
            !instance.render_window(source.source, grown.target, WindowDrawMode::Owner, 2, error));
        CHECK(!texture_probe::fail_next);
        CHECK(instance.window_pose(WindowPoseSelection::Committed)->tick == 1);
        CHECK(render(instance, source, initial, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            initial.pixel(8, 16), {32, 32, 0, 255}, "failed resize preserves committed storage"));
        GLint framebuffer = 0, texture = 0, active = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        CHECK(render(instance, source, grown, WindowDrawMode::Owner, 2, error));
        GLint after = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &after);
        CHECK(after == framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &after);
        CHECK(after == active);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &after);
        CHECK(after == texture);
        CHECK(pixel_is(grown.pixel(24, 12), {48, 24, 0, 255}, "grown private extent"));
        const auto *pose = instance.window_pose(WindowPoseSelection::Committed);
        CHECK(pose &&
              std::abs(pose->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED, EVENT_SEED), 2)) < 0.0001F);
        const auto allocated = instance.statistics().allocations;
        CHECK(render(instance, source, grown, WindowDrawMode::Owner, 2, error));
        CHECK(instance.statistics().allocations == allocated);
        CHECK(observe_project(instance,
            observation(3, Event::Move, ACQUISITION_SEED, EVENT_SEED, 16, 20),
            *values,
            error));
        shrunk.target.private_clip = Clip{0, 0, 16, 20};
        CHECK(render(instance, source, shrunk, WindowDrawMode::Owner, 3, error));
        CHECK(pixel_is(shrunk.pixel(8, 10), {16, 20, 0, 255}, "shrunk private extent"));
        pose = instance.window_pose(WindowPoseSelection::Committed);
        CHECK(pose &&
              std::abs(pose->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED, EVENT_SEED), 3)) < 0.0001F);
        CHECK(instance.statistics().initialize_passes == 1);
    }

    Package depth_resize_package(const std::string &wasm, bool named, bool fixed) {
        auto package = make_package(wasm);
        Texture first;
        first.name = "resize_depth_first";
        first.lifetime = Lifetime::Transient;
        Texture second = first;
        second.name = "resize_depth_second";
        if (fixed) second.size.width = second.size.height = 32;
        package.textures = {first, second};
        Pass pass;
        pass.name = "resize_depth_first_pass";
        pass.phase = Phase::Render;
        pass.vertex = R"(
            layout(location = 0) in highp vec2 position;
            layout(location = 1) in highp vec4 vertex_color;
            out highp vec2 hypr_uv;
            out highp vec4 vertex_tint;
            void main() {
                const vec2 points[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
                vec2 p = points[gl_VertexID % 3] + 0.0001 * position;
                gl_Position = vec4(p, 0.0, 1.0);
                hypr_uv = p * 0.5 + 0.5;
                vertex_tint = vertex_color;
            }
        )";
        pass.mesh = 0;
        pass.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() { gl_FragDepth = 0.25; color = vec4(vertex_tint.r, 0.0, 0.0, vertex_tint.a); }
        )";
        pass.outputs = {{ResourceKind::Texture, 0, Side::Single}};
        pass.depth_test = DepthTest::Less;
        if (named) pass.depth_attachment = DepthAttachmentOptions{"resize_depth", true, true};
        pass.clear = true;
        Pass other = pass;
        other.name = "resize_depth_second_pass";
        other.outputs = {{ResourceKind::Texture, 1, Side::Single}};
        Pass load = pass;
        load.name = "resize_depth_load";
        load.depth_attachment = DepthAttachmentOptions{"resize_depth", false, false};
        load.clear = false;
        load.fragment = R"(
            in highp vec4 vertex_tint;
            layout(location = 0) out highp vec4 color;
            void main() { gl_FragDepth = 0.75; color = vec4(0.0, vertex_tint.g, 0.0, vertex_tint.a); }
        )";
        auto &present = package.passes.back();
        present.vertex = default_vertex();
        present.mesh = -1;
        present.fragment = R"(
            uniform highp sampler2D image;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(image, hypr_uv); }
        )";
        present.inputs = {{"image",
            {ResourceKind::Texture, static_cast<std::uint16_t>(named ? 0 : 1), Side::Single}}};
        if (named)
            package.passes.insert(package.passes.end() - 1, {pass, load, other});
        else
            package.passes.insert(package.passes.end() - 1, {pass, other});
        return package;
    }

    bool caller_depth_content_is_retained(const TargetImage &target) {
        const auto program = gl_harness::build_program(R"(#version 300 es
            void main() {
                vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
                gl_Position = vec4(p, 0.0, 1.0);
            })",
            R"(#version 300 es
            precision highp float;
            layout(location = 0) out vec4 color;
            void main() { gl_FragDepth = 0.5; color = vec4(0.0, 1.0, 0.0, 1.0); }
        )");
        if (!program) return false;
        GLint previous_program = 0, previous_vao = 0, function = 0;
        std::array<GLint, 4> viewport{};
        GLboolean mask = GL_FALSE;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vao);
        glGetIntegerv(GL_DEPTH_FUNC, &function);
        glGetIntegerv(GL_VIEWPORT, viewport.data());
        glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
        const bool enabled = glIsEnabled(GL_DEPTH_TEST);
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glUseProgram(program);
        glViewport(0, 0, 32, 32);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_FALSE);
        const std::array<GLfloat, 4> black{0, 0, 0, 1};
        glClearBufferfv(GL_COLOR, 0, black.data());
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const bool retained =
            pixel_is(target.pixel(16, 16), {0, 0, 0, 255}, "caller depth content");
        glDepthMask(mask);
        glDepthFunc(static_cast<GLenum>(function));
        if (!enabled) glDisable(GL_DEPTH_TEST);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glUseProgram(static_cast<GLuint>(previous_program));
        glBindVertexArray(static_cast<GLuint>(previous_vao));
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
        return retained;
    }

    void lifecycle_depth_resize(const std::string &wasm) {
        for (unsigned scenario = 0; scenario < 6; ++scenario) {
            const bool named = scenario != 4;
            const bool fixed = scenario == 4 || scenario == 5;
            auto package = depth_resize_package(wasm, named, fixed);
            const auto values = parameter_values(package);
            Program program;
            Instance instance;
            std::string error;
            if (!values ||
                !program.initialize_window(std::move(package), *values, error, eglGetProcAddress)) {
                std::fprintf(stderr,
                    "prepare depth resize scenario %u: %s\n",
                    scenario,
                    values ? error.c_str() : "invalid parameter values");
                CHECK(false);
                continue;
            }
            texture_probe::first_name = 0;
            texture_probe::record = true;
            const bool initialized = instance.initialize(program, 32, 32, error);
            texture_probe::record = false;
            if (!initialized)
                std::fprintf(
                    stderr, "initialize depth resize scenario %u: %s\n", scenario, error.c_str());
            CHECK(initialized);
            if (!initialized) continue;
            const auto oldTexture = texture_probe::first_name;
            CHECK(oldTexture != 0);
            const SourceImage source;
            TargetImage initial(32, 32);
            const TargetImage grown(48, 24);
            if (!initial.valid || !grown.valid) {
                CHECK(false);
                continue;
            }
            if (!observe_project(instance, observation(1, Event::Open), *values, error)) continue;
            if (!render(instance, source, initial, WindowDrawMode::Owner, 1, error)) {
                CHECK(false);
                continue;
            }
            CHECK(pixel_is(initial.pixel(16, 16), {255, 0, 0, 255}, "depth before resize"));
            if (!observe_project(instance,
                    observation(2, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
                    *values,
                    error))
                continue;
            GLuint caller_depth = 0;
            glGenRenderbuffers(1, &caller_depth);
            glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 32, 32);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, initial.target.framebuffer);
            glFramebufferRenderbuffer(
                GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
            const GLfloat callerDepthValue = 0.25F;
            glDepthMask(GL_TRUE);
            glClearBufferfv(GL_DEPTH, 0, &callerDepthValue);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, scenario == 3 ? oldTexture : source.source.texture);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, source.source.texture);
            const auto texturesBefore = texture_probe::calls;
            const auto depthBefore = renderbuffer_probe::calls;
            if (scenario == 0) renderbuffer_probe::fail_next = true;
            if (scenario == 1) framebuffer_probe::fail_on_call = 2;
            if (scenario == 2) renderbuffer_probe::fail_restore = true;
            const bool grownOk = instance.render_window(
                source.source, grown.target, WindowDrawMode::Owner, 2, error);
            if (scenario == 0) CHECK(!std::exchange(renderbuffer_probe::fail_next, false));
            if (scenario == 1) CHECK(std::exchange(framebuffer_probe::fail_on_call, 0) == 0);
            if (scenario == 2) {
                CHECK(!std::exchange(renderbuffer_probe::fail_restore, false));
                CHECK(!std::exchange(renderbuffer_probe::restore_pending, false));
            }
            if (scenario == 4) {
                CHECK(grownOk);
                CHECK(renderbuffer_probe::calls == depthBefore + 1);
                CHECK(observe_project(instance,
                    observation(3, Event::Move, ACQUISITION_SEED, EVENT_SEED, 32, 32),
                    *values,
                    error));
                initial.target.private_clip = Clip{0, 0, 16, 32};
                const auto beforeMerge = renderbuffer_probe::calls;
                CHECK(render(instance, source, initial, WindowDrawMode::Owner, 3, error));
                CHECK(renderbuffer_probe::calls == beforeMerge);
                CHECK(pixel_is(initial.pixel(8, 16),
                    {255, 0, 0, 255},
                    "unchanged framebuffer after depth regroup"));
            } else {
                CHECK(!grownOk);
                CHECK(!error.empty());
                if (scenario == 3 || scenario == 5) {
                    CHECK(texture_probe::calls == texturesBefore);
                    CHECK(renderbuffer_probe::calls == depthBefore);
                }
                GLint active = 0, rb = 0, draw = 0, attached = 0, unit1 = 0;
                glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
                glGetIntegerv(GL_RENDERBUFFER_BINDING, &rb);
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                    GL_DEPTH_ATTACHMENT,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                    &attached);
                glActiveTexture(GL_TEXTURE1);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &unit1);
                glActiveTexture(GL_TEXTURE2);
                CHECK(active == GL_TEXTURE2 && rb == static_cast<GLint>(caller_depth));
                CHECK(draw == static_cast<GLint>(initial.target.framebuffer));
                CHECK(attached == static_cast<GLint>(caller_depth));
                CHECK(unit1 ==
                      static_cast<GLint>(scenario == 3 ? oldTexture : source.source.texture));
                CHECK(caller_depth_content_is_retained(initial));
                if (scenario == 3) {
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, 0);
                    glActiveTexture(GL_TEXTURE2);
                }
                CHECK(render(instance, source, initial, WindowDrawMode::Replay, 1, error));
                CHECK(pixel_is(initial.pixel(16, 16), {255, 0, 0, 255}, "depth rollback replay"));
                if (scenario != 5) {
                    CHECK(render(instance, source, grown, WindowDrawMode::Owner, 2, error));
                    CHECK(pixel_is(grown.pixel(24, 12), {255, 0, 0, 255}, "depth resize retry"));
                }
            }
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, initial.target.framebuffer);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glDeleteRenderbuffers(1, &caller_depth);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
        }
    }

    void lifecycle_depth_resize_budget(const std::string &wasm) {
        auto package = depth_resize_package(wasm, true, false);
        const auto values = parameter_values(package);
        Program program;
        Instance baseline;
        std::string error;
        const bool prepared =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            baseline.initialize(program, 32, 32, error);
        if (!prepared)
            std::fprintf(stderr,
                "prepare depth resize budget: %s\n",
                values ? error.c_str() : "invalid parameter values");
        CHECK(prepared);
        if (!prepared) return;
        const auto capacity = ancillary_capacity(baseline);
        constexpr std::uint64_t candidateBytes = 3 * 48 * 24 * 4;
        constexpr std::uint64_t replacedBytes = 3 * 32 * 32 * 4;
        CHECK(capacity > candidateBytes);
        if (capacity <= candidateBytes) return;
        baseline.release();
        for (unsigned over = 0; over != 2; ++over) {
            Instance instance;
            // Held memory is what is bounded: the replaced objects do not count.
            const auto reservation = capacity - candidateBytes + replacedBytes + over;
            if (!instance.initialize(program, 32, 32, error, reservation)) {
                std::fprintf(
                    stderr, "initialize depth resize budget %u: %s\n", over, error.c_str());
                CHECK(false);
                continue;
            }
            const SourceImage source;
            const TargetImage initial(32, 32);
            const TargetImage grown(48, 24);
            if (!initial.valid || !grown.valid) {
                CHECK(false);
                continue;
            }
            if (!observe_project(instance, observation(1, Event::Open), *values, error)) continue;
            if (!render(instance, source, initial, WindowDrawMode::Owner, 1, error)) {
                CHECK(false);
                continue;
            }
            if (!observe_project(instance,
                    observation(2, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
                    *values,
                    error))
                continue;
            const auto allocations = texture_probe::calls;
            const bool result = instance.render_window(
                source.source, grown.target, WindowDrawMode::Owner, 2, error);
            CHECK(result == (over == 0));
            if (over) {
                CHECK(error.find("128 MiB") != std::string::npos);
                CHECK(texture_probe::calls == allocations);
                CHECK(render(instance, source, initial, WindowDrawMode::Replay, 1, error));
                CHECK(pixel_is(initial.pixel(16, 16), {255, 0, 0, 255}, "depth budget rollback"));
            } else {
                CHECK(pixel_is(grown.pixel(24, 12), {255, 0, 0, 255}, "depth budget boundary"));
            }
        }
    }

    Package make_capture_package(std::string wasm, std::string project = "capture_project") {
        auto package = make_package(std::move(wasm));
        package.buffers.clear();
        package.meshes.clear();
        Parameter model;
        model.name = "model";
        model.initial = scalar(0.F);
        model.minimum = 0.0;
        model.maximum = 1.0;
        Parameter output = model;
        output.name = "output_value";
        Parameter previous = model;
        previous.name = "previous_value";
        Parameter history = model;
        history.name = "history";
        package.parameters = {model, output, previous, history};
        package.window_lifecycle->capture_projection = WindowCaptureProjection{
            .project = std::move(project), .model_parameters = {0}, .history_parameters = {3}};
        package.passes[0].cpu = "capture_begin";
        package.passes[1].cpu = "capture_observe";
        package.passes[1].cpu_parameters = {0};
        package.passes[2].cpu = "capture_live_project";
        package.passes[2].cpu_parameters = {1, 2};
        package.passes[2].outputs.clear();
        auto &raster = package.passes[3];
        raster.mesh = -1;
        raster.vertex = default_vertex();
        raster.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { color = vec4(output_value, previous_value, 0.0, 1.0); }
        )";
        return package;
    }

    std::string capture_guest(const char *path) {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    }
    bool capture_input(const Instance &instance, HyprimateWindowObservationV1 &input) {
        const auto *model = instance.capture_model_observation();
        CHECK(model != nullptr);
        if (!model) return false;
        input = *model;
        input.phase = HyprimateWindowProject;
        input.delta_s = 0;
        return true;
    }

    Frame capture_frame(const HyprimateWindowObservationV1 &input) {
        auto frame = worker_frame(input);
        frame.event = input.event == HyprimateOpen     ? Event::Open
                      : input.event == HyprimateClose  ? Event::Close
                      : input.event == HyprimateResize ? Event::Resize
                                                       : Event::Move;
        return frame;
    }

    bool project_capture(
        Instance &instance, const HyprimateWindowObservationV1 &input, std::string &error) {
        const bool result = instance.project_capture(input, capture_frame(input), error);
        if (!result)
            std::fprintf(stderr,
                "capture projection tick %llu: %s\n",
                static_cast<unsigned long long>(input.tick),
                error.c_str());
        return result;
    }
    void capture_depth_peak_boundary(SourceImage &source) {
        auto package = make_capture_package(capture_guest(HYPRIMATE_CAPTURE_GUEST));
        Texture intermediate;
        intermediate.name = "capture_depth_peak";
        intermediate.lifetime = Lifetime::Transient;
        package.textures.push_back(intermediate);
        Pass raster;
        raster.name = "capture_depth_peak_pass";
        raster.phase = Phase::Render;
        raster.vertex = default_vertex();
        raster.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { gl_FragDepth = 0.25; color = vec4(output_value, 0.0, 0.0, 1.0); }
        )";
        raster.outputs = {{ResourceKind::Texture, 0, Side::Single}};
        raster.depth_test = DepthTest::Less;
        raster.clear = true;
        package.passes.insert(package.passes.end() - 1, raster);
        auto &present = package.passes.back();
        present.fragment = R"(
            uniform highp sampler2D image;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(image, hypr_uv); }
        )";
        present.inputs = {{"image", {ResourceKind::Texture, 0, Side::Single}}};
        const auto values = parameter_values(package);
        Program program;
        Instance baseline;
        const TargetImage owner(32, 32), captured(32, 32);
        std::string error;
        const bool prepared =
            values && owner.valid && captured.valid &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            baseline.initialize(program, 32, 32, error);
        if (!prepared)
            std::fprintf(stderr,
                "prepare capture depth peak: %s\n",
                values ? error.c_str() : "invalid parameter values");
        CHECK(prepared);
        if (!prepared) return;
        const auto start = [&](Instance &instance, HyprimateWindowObservationV1 &capture) {
            return observe_project(instance, observation(1, Event::Open), *values, error) &&
                   render(instance, source, owner, WindowDrawMode::Owner, 1, error) &&
                   capture_input(instance, capture) && project_capture(instance, capture, error) &&
                   instance.render_capture(source.source, captured.target, error);
        };
        HyprimateWindowObservationV1 capture{};
        if (!start(baseline, capture)) {
            CHECK(false);
            return;
        }
        const auto capacity = ancillary_capacity(baseline);
        constexpr std::uint64_t candidateBytes = 2 * 48 * 24 * 4;
        constexpr std::uint64_t replacedBytes = 2 * 32 * 32 * 4;
        CHECK(capacity > candidateBytes);
        if (capacity <= candidateBytes) return;
        baseline.release();
        for (unsigned over = 0; over != 2; ++over) {
            Instance instance;
            // Held memory is what is bounded: the replaced objects do not count.
            const auto reservation = capacity - candidateBytes + replacedBytes + over;
            if (!instance.initialize(program, 32, 32, error, reservation)) {
                CHECK(false);
                continue;
            }
            if (!start(instance, capture)) {
                CHECK(false);
                continue;
            }
            capture.capture[2] = 48;
            capture.capture[3] = 24;
            if (!project_capture(instance, capture, error)) {
                CHECK(false);
                continue;
            }
            const auto allocations = texture_probe::calls;
            const bool result = instance.render_capture(source.source, captured.target, error);
            CHECK(result == (over == 0));
            if (over) {
                CHECK(error.find("128 MiB") != std::string::npos);
                CHECK(texture_probe::calls == allocations);
                CHECK(render(instance, source, owner, WindowDrawMode::Replay, 1, error));
                CHECK(
                    pixel_is(owner.pixel(16, 16), {26, 0, 0, 255}, "capture depth peak rollback"));
            } else {
                CHECK(pixel_is(
                    captured.pixel(16, 16), {26, 0, 0, 255}, "capture depth peak boundary"));
            }
        }
    }

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    void smoke_close_capture_isolation(SourceImage &source, bool enabled) {
        auto package = make_capture_package(capture_guest(HYPRIMATE_CAPTURE_GUEST));
        const auto values = parameter_values(package);
        Program program;
        Instance instance, control;
        const TargetImage owner(32, 32), reference(32, 32), captured(32, 32);
        std::string error;
        const bool ready =
            values && owner.valid && reference.valid && captured.valid &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error) &&
            control.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        // Keep the independent control out of the private live-timing budget.
        control.diagnostic_timing(true);
        const auto open = observation(1, Event::Open);
        CHECK(observe_project(instance, open, *values, error));
        CHECK(observe_project(control, open, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        CHECK(render(control, source, reference, WindowDrawMode::Owner, 1, error));
        CHECK(owner.pixel(16, 16) == reference.pixel(16, 16));

        FILE *log = std::tmpfile();
        const int saved = dup(STDERR_FILENO);
        if (!log || saved < 0 || dup2(fileno(log), STDERR_FILENO) < 0) {
            if (saved >= 0) close(saved);
            if (log) std::fclose(log);
            CHECK(false);
            return;
        }
        for (std::uint64_t tick = 2; tick <= 6; ++tick) {
            auto input = observation(tick, Event::Close);
            input.previous_event = tick == 2 ? HyprimateOpen : HyprimateClose;
            CHECK(observe_project(instance, input, *values, error));
            CHECK(observe_project(control, input, *values, error));
            const auto *stage = instance.window_pose(WindowPoseSelection::Staged);
            CHECK(stage && stage->tick == tick);
            const float progress = stage ? stage->pose.progress : -1.F;
            const auto before = instance.statistics();
            const auto old_pixel = owner.pixel(16, 16);
            HyprimateWindowObservationV1 capture{};
            const bool have_capture = capture_input(instance, capture);
            CHECK(have_capture && capture.event == HyprimateClose);
            std::fflush(stderr);
            const auto log_before = std::ftell(log);
            finish_probe::calls = 0;
            finish_probe::active = true;
            if (have_capture) {
                CHECK(project_capture(instance, capture, error));
                CHECK(instance.render_capture(source.source, captured.target, error));
                CHECK(project_capture(instance, capture, error));
                CHECK(instance.render_capture(source.source, captured.target, error));
            }
            finish_probe::active = false;
            std::fflush(stderr);
            CHECK(finish_probe::calls == 0);
            CHECK(std::ftell(log) == log_before);
            CHECK(instance.statistics().draws == before.draws);
            CHECK(instance.statistics().update_passes == before.update_passes);
            const auto captured_pixel = captured.pixel(16, 16);
            CHECK(captured_pixel[0] == captured_pixel[1]);
            CHECK(owner.pixel(16, 16) == old_pixel);
            stage = instance.window_pose(WindowPoseSelection::Staged);
            CHECK(stage && stage->tick == tick && stage->pose.progress == progress);

            finish_probe::calls = 0;
            finish_probe::active = true;
            CHECK(render(instance, source, owner, WindowDrawMode::Owner, tick, error));
            finish_probe::active = false;
            CHECK(finish_probe::calls == (enabled && tick <= 5 ? 4U : 0U));
            CHECK(render(control, source, reference, WindowDrawMode::Owner, tick, error));
            CHECK(captured_pixel[0] == owner.pixel(16, 16)[0]);
            CHECK(owner.pixel(16, 16) == reference.pixel(16, 16));
        }
        std::fflush(stderr);
        dup2(saved, STDERR_FILENO);
        close(saved);
        std::rewind(log);
        std::string output;
        char buffer[1024];
        while (const auto n = std::fread(buffer, 1, sizeof(buffer), log)) output.append(buffer, n);
        std::fclose(log);
        unsigned frames = 0;
        for (std::size_t pos = 0;
            (pos = output.find("smoke-live-frame number=", pos)) != std::string::npos;
            pos += sizeof("smoke-live-frame number=") - 1)
            ++frames;
        CHECK(frames == (enabled ? 4U : 0U));
    }
#endif

    void capture_lifecycle_tests(const SourceImage &source) {
        const auto wasm = capture_guest(HYPRIMATE_CAPTURE_GUEST);
        CHECK(!wasm.empty());
        if (wasm.empty()) return;
        for (const char *path :
            {HYPRIMATE_CAPTURE_UNBOUNDED_GUEST, HYPRIMATE_CAPTURE_LARGE_GUEST}) {
            auto package = make_capture_package(capture_guest(path));
            const auto values = parameter_values(package);
            Program program;
            std::string error;
            CHECK(values && !program.initialize_window(
                                std::move(package), *values, error, eglGetProcAddress));
        }
        for (const char *name : {"missing_capture_project", "capture_wrong_signature"}) {
            auto package = make_capture_package(wasm, name);
            const auto values = parameter_values(package);
            Program rejected;
            std::string error;
            CHECK(values && !rejected.initialize_window(
                                std::move(package), *values, error, eglGetProcAddress));
        }
        for (const char *export_name :
            {"capture_trap", "capture_forbidden_owner", "capture_forbidden_undeclared"}) {
            auto package = make_capture_package(wasm, export_name);
            const auto values = parameter_values(package);
            Program program;
            Instance instance;
            std::string error;
            const bool ready =
                values &&
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
                instance.initialize(program, 32, 32, error);
            CHECK(ready);
            if (!ready) continue;
            const auto input = observation(1, Event::Open);
            HyprimateWindowStepResultV1 step{};
            CHECK(instance.observe_window(input, *values, step, error));
            HyprimateWindowObservationV1 capture{};
            if (!capture_input(instance, capture)) continue;
            CHECK(!project_capture(instance, capture, error));
            CHECK(instance.capture_pose() == nullptr);
        }
        for (const auto failure : {101ULL, 102ULL, 103ULL, 104ULL}) {
            auto package = make_capture_package(wasm);
            const auto values = parameter_values(package);
            Program program;
            Instance instance;
            std::string error;
            const bool ready =
                values &&
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
                instance.initialize(program, 32, 32, error);
            CHECK(ready);
            if (!ready) continue;
            HyprimateWindowStepResultV1 step{};
            const auto first = observation(1, Event::Open);
            CHECK(instance.observe_window(first, *values, step, error));
            const auto bad = observation(2, Event::Move, failure);
            CHECK(!instance.observe_window(bad, *values, step, error));
            const auto *published = instance.capture_model_observation();
            CHECK(published && published->tick == 1);
        }
        auto package = make_capture_package(wasm);
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        const TargetImage owner(32, 32);
        const TargetImage captured(32, 32);
        auto input = observation(1, Event::Open);
        CHECK(observe_project(instance, input, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(owner.pixel(16, 16), {26, 0, 0, 255}, "live before capture"));
        HyprimateWindowObservationV1 capture{};
        if (!capture_input(instance, capture)) return;
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(captured.pixel(16, 16), {26, 0, 0, 255}, "first capture model"));
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(captured.pixel(16, 16), {26, 26, 0, 255}, "repeated capture history"));
        input = observation(2, Event::Move);
        CHECK(observe_project(instance, input, *values, error));
        if (!capture_input(instance, capture)) return;
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(captured.pixel(16, 16), {51, 26, 0, 255}, "new observed capture model"));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 2, error));
        CHECK(pixel_is(owner.pixel(16, 16), {51, 0, 0, 255}, "live heap unaffected by capture"));
        draw_probe::fail_next = true;
        CHECK(project_capture(instance, capture, error));
        CHECK(!instance.render_capture(source.source, captured.target, error));
        CHECK(instance.capture_pose() == nullptr);
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(
            captured.pixel(16, 16), {51, 0, 0, 255}, "capture retry after raster failure"));
        auto trapping_capture = capture;
        trapping_capture.capture[2] = 31;
        CHECK(!project_capture(instance, trapping_capture, error));
        CHECK(instance.capture_pose() == nullptr);
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(
            pixel_is(captured.pixel(16, 16), {51, 0, 0, 255}, "capture retry after project trap"));
        instance.release();
        CHECK(instance.capture_model_observation() == nullptr);
        CHECK(instance.capture_pose() == nullptr);
    }

    void capture_gpu_isolation_tests(const SourceImage &source) {
        const auto wasm = capture_guest(HYPRIMATE_CAPTURE_GUEST);
        auto package = make_capture_package(wasm);
        package.textures = {Texture{.name = "feedback", .ping_pong = true}};
        Pass update;
        update.name = "feedback_update";
        update.phase = Phase::Update;
        update.vertex = default_vertex();
        update.fragment = R"(
            uniform highp sampler2D previous;
            uniform highp sampler2D borrowed_source;
            layout(location = 0) out highp vec4 color;
            void main() { color = 0.5 * (texture(previous, hypr_uv) + texture(borrowed_source, hypr_uv)); }
        )";
        update.inputs = {
            Binding{"previous", Ref{ResourceKind::Texture, 0, Side::Read}},
            Binding{"borrowed_source", Ref{ResourceKind::Source, 0, Side::Single}},
        };
        update.outputs = {Ref{ResourceKind::Texture, 0, Side::Write}};
        update.clear = false;
        package.passes.insert(package.passes.begin() + 3, std::move(update));
        auto &raster = package.passes.back();
        raster.fragment = R"(
            uniform highp sampler2D feedback_read;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(feedback_read, hypr_uv); }
        )";
        raster.inputs = {Binding{"feedback_read", Ref{ResourceKind::Texture, 0, Side::Read}}};
        const auto values = parameter_values(package);
        Program program;
        Instance instance, control;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error) &&
            control.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        const TargetImage owner(32, 32);
        const TargetImage reference(32, 32);
        const TargetImage captured(32, 32);
        const auto input = observation(1, Event::Open);
        CHECK(observe_project(instance, input, *values, error));
        CHECK(observe_project(control, input, *values, error));
        source.set({200, 40, 20, 255});
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        CHECK(render(control, source, reference, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(owner.pixel(16, 16), {100, 20, 10, 128}, "owner feedback before capture"));
        CHECK(pixel_is(reference.pixel(16, 16), owner.pixel(16, 16), "control owner feedback"));
        HyprimateWindowObservationV1 capture{};
        if (!capture_input(instance, capture)) return;
        source.set({20, 200, 60, 255});
        CHECK(project_capture(instance, capture, error));
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        finish_probe::calls = 0;
        finish_probe::active = true;
#endif
        CHECK(instance.render_capture(source.source, captured.target, error));
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        finish_probe::active = false;
        CHECK(finish_probe::calls == 0);
#endif
        CHECK(
            pixel_is(captured.pixel(16, 16), {10, 100, 30, 128}, "private capture feedback prime"));
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(
            captured.pixel(16, 16), {15, 150, 45, 192}, "private capture feedback advances"));
        CHECK(render(instance, source, owner, WindowDrawMode::Replay, 1, error));
        CHECK(render(control, source, reference, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            owner.pixel(16, 16), {100, 20, 10, 128}, "capture leaves owner feedback unchanged"));
        CHECK(pixel_is(
            owner.pixel(16, 16), reference.pixel(16, 16), "capture replay matches control"));
        source.set({255, 255, 255, 255});
    }

    void capture_combined_budget_test(const SourceImage &source) {
        auto package = make_capture_package(capture_guest(HYPRIMATE_CAPTURE_GUEST));
        for (unsigned i = 0; i < 4; ++i) {
            Texture texture;
            texture.name = "budget_texture_" + std::to_string(i);
            texture.size.width = texture.size.height = 2048;
            package.textures.push_back(std::move(texture));
        }
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        const TargetImage owner(32, 32);
        const TargetImage captured(32, 32);
        const auto input = observation(1, Event::Open);
        CHECK(observe_project(instance, input, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(owner.pixel(16, 16), {26, 0, 0, 255}, "budget owner before capture"));
        HyprimateWindowObservationV1 capture{};
        if (!capture_input(instance, capture)) return;
        const bool projected = project_capture(instance, capture, error);
        const bool rendered =
            projected && instance.render_capture(source.source, captured.target, error);
        CHECK(!rendered);
        CHECK(!error.empty());
        CHECK(render(instance, source, owner, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            owner.pixel(16, 16), {26, 0, 0, 255}, "budget rejection preserves live replay"));
    }

    void textureless_capture_resize_then_initialize(const std::string &wasm) {
        auto package = make_package(wasm);
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        const SourceImage source;
        const TargetImage owner(32, 32);
        const TargetImage grown(48, 24);
        CHECK(owner.valid && grown.valid);
        if (!owner.valid || !grown.valid) return;
        CHECK(observe_project(instance, observation(1, Event::Open), *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        // No texture scales with the capture, so a mismatched initialize is
        // rejected until the raster itself resizes to the new extent; the
        // rejection leaves the current capture untouched.
        CHECK(!instance.initialize(program, 48, 24, error));
        CHECK(instance.initialize(program, 32, 32, error));
        CHECK(observe_project(instance,
            observation(2, Event::Move, ACQUISITION_SEED, EVENT_SEED, 48, 24),
            *values,
            error));
        CHECK(render(instance, source, grown, WindowDrawMode::Owner, 2, error));
        // The successful no-texture-change resize commits the new capture:
        // initialize at the grown extent takes the same-size fast path, and
        // the old extent is now the rejected mismatch.
        CHECK(instance.initialize(program, 48, 24, error));
        CHECK(!instance.initialize(program, 32, 32, error));
        CHECK(instance.initialize(program, 48, 24, error));
    }

    void capture_resize_peak_budget(const SourceImage &source) {
        auto package = make_capture_package(capture_guest(HYPRIMATE_CAPTURE_GUEST));
        for (unsigned i = 0; i < 2; ++i) {
            Texture fixed;
            fixed.name = "peak_fixed_" + std::to_string(i);
            fixed.size.width = fixed.size.height = 2048;
            package.textures.push_back(std::move(fixed));
        }
        Texture transient;
        transient.name = "peak_transient";
        transient.lifetime = Lifetime::Transient;
        package.textures.push_back(std::move(transient));
        Pass intermediate;
        intermediate.name = "peak_intermediate";
        intermediate.phase = Phase::Render;
        intermediate.vertex = default_vertex();
        intermediate.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() { color = vec4(output_value, 0.0, 0.0, 1.0); }
        )";
        intermediate.outputs = {Ref{ResourceKind::Texture, 2, Side::Single}};
        package.passes.insert(package.passes.end() - 1, std::move(intermediate));
        auto &raster = package.passes.back();
        raster.fragment = R"(
            uniform highp sampler2D intermediate_image;
            layout(location = 0) out highp vec4 color;
            void main() { color = texture(intermediate_image, hypr_uv); }
        )";
        raster.inputs = {
            Binding{"intermediate_image", Ref{ResourceKind::Texture, 2, Side::Single}}};
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 1536, 1536, error);
        CHECK(ready);
        if (!ready) return;
        const TargetImage owner(32, 32);
        const TargetImage captured(32, 32);
        const auto input = observation(1, Event::Open, ACQUISITION_SEED, EVENT_SEED, 1536, 1536);
        CHECK(observe_project(instance, input, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        HyprimateWindowObservationV1 capture{};
        if (!capture_input(instance, capture)) return;
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(captured.pixel(16, 16), {26, 0, 0, 255}, "capture before peak resize"));
        // Old plus new textures exceed the lane's budget here, but what it holds
        // afterwards fits, so the momentary peak uses the window headroom.
        capture.capture[2] = capture.capture[3] = 2048;
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        capture.capture[2] = capture.capture[3] = 2560;
        CHECK(project_capture(instance, capture, error));
        CHECK(!instance.render_capture(source.source, captured.target, error));
        CHECK(error.find("128 MiB") != std::string::npos);
        CHECK(instance.capture_pose() == nullptr);
        CHECK(render(instance, source, owner, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            owner.pixel(16, 16), {26, 0, 0, 255}, "resize peak rejection preserves owner"));
    }

    void capture_depth_resize_and_alias(const SourceImage &source) {
        auto package = make_capture_package(capture_guest(HYPRIMATE_CAPTURE_GUEST));
        auto &raster = package.passes.back();
        raster.depth_test = DepthTest::Less;
        raster.fragment = R"(
            layout(location = 0) out highp vec4 color;
            void main() {
                gl_FragDepth = 0.25;
                color = vec4(output_value, previous_value, 0.0, 1.0);
            }
        )";
        const auto values = parameter_values(package);
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            values &&
            program.initialize_window(std::move(package), *values, error, eglGetProcAddress) &&
            instance.initialize(program, 32, 32, error);
        CHECK(ready);
        if (!ready) return;
        TargetImage owner(32, 32), captured(32, 32), resized(48, 24);
        if (!owner.valid || !captured.valid || !resized.valid) {
            CHECK(false);
            return;
        }
        owner.target.private_output = PrivateOutput{32, 32, 32 * 32 * 8 + 48 * 24 * 4};
        captured.target.private_output = PrivateOutput{32, 32, 32 * 32 * 8 + 48 * 24 * 4};
        resized.target.private_output = PrivateOutput{48, 24, 32 * 32 * 8 + 48 * 24 * 4};
        const auto input = observation(1, Event::Open);
        CHECK(observe_project(instance, input, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        HyprimateWindowObservationV1 capture{};
        if (!capture_input(instance, capture)) return;
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(captured.pixel(16, 16), {26, 0, 0, 255}, "capture depth first draw"));

        capture.capture[2] = 48;
        capture.capture[3] = 24;
        CHECK(project_capture(instance, capture, error));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, owner.target.framebuffer);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, source.source.texture);
        CHECK(instance.render_capture(source.source, resized.target, error));
        GLint framebuffer = 0, active = 0, texture = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        CHECK(framebuffer == static_cast<GLint>(owner.target.framebuffer));
        CHECK(active == GL_TEXTURE2);
        CHECK(texture == static_cast<GLint>(source.source.texture));
        CHECK(pixel_is(resized.pixel(16, 12), {26, 26, 0, 255}, "resized capture retains history"));

        CHECK(project_capture(instance, capture, error));
        auto aliased = source.source;
        aliased.texture = resized.target.texture;
        CHECK(!instance.render_capture(aliased, resized.target, error));
        CHECK(instance.capture_pose() == nullptr);
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, resized.target, error));
        CHECK(pixel_is(
            resized.pixel(16, 12), {26, 0, 0, 255}, "alias rejection discards capture history"));
        CHECK(render(instance, source, owner, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(owner.pixel(16, 16), {26, 0, 0, 255}, "capture resize leaves owner intact"));
        instance.release();
        CHECK(instance.initialize(program, 32, 32, error));
        CHECK(observe_project(instance, input, *values, error));
        CHECK(render(instance, source, owner, WindowDrawMode::Owner, 1, error));
        CHECK(capture_input(instance, capture));
        CHECK(project_capture(instance, capture, error));
        CHECK(instance.render_capture(source.source, captured.target, error));
        CHECK(pixel_is(
            captured.pixel(16, 16), {26, 0, 0, 255}, "reinitialized capture starts clean"));
        glActiveTexture(GL_TEXTURE0);
    }

    bool run(const std::string &guest_path,
        const std::string &worker_guest_path,
        const std::string &handoff_guest_path,
        const std::string &close_guest_path,
        hyprimate::compute::Backend backend) {
        std::ifstream guest(guest_path, std::ios::binary);
        std::ifstream worker_guest(worker_guest_path, std::ios::binary);
        std::ifstream handoff_guest(handoff_guest_path, std::ios::binary);
        std::ifstream close_guest(close_guest_path, std::ios::binary);
        if (!guest || !worker_guest || !handoff_guest || !close_guest) {
            std::fprintf(stderr, "cannot read lifecycle, worker, handoff, or Close guest\n");
            return false;
        }
        const std::string wasm{
            std::istreambuf_iterator<char>{guest}, std::istreambuf_iterator<char>{}};
        const std::string workerWasm{
            std::istreambuf_iterator<char>{worker_guest}, std::istreambuf_iterator<char>{}};
        const std::string handoffWasm{
            std::istreambuf_iterator<char>{handoff_guest}, std::istreambuf_iterator<char>{}};
        const std::string closeWasm{
            std::istreambuf_iterator<char>{close_guest}, std::istreambuf_iterator<char>{}};
        CHECK(!wasm.empty());
        CHECK(!workerWasm.empty());
        CHECK(!handoffWasm.empty());
        CHECK(!closeWasm.empty());
        if (wasm.empty() || workerWasm.empty() || handoffWasm.empty() || closeWasm.empty())
            return false;

        auto package = make_package(wasm);
        const auto defaults = parameter_values(package);
        CHECK(defaults.has_value());
        if (!defaults) return false;
        std::string error;
        Program program;
        const bool prepared =
            program.initialize_window(std::move(package), *defaults, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "prepare lifecycle package: %s\n", error.c_str());
        CHECK(prepared);
        if (!prepared) return false;

        SourceImage source;
        capture_lifecycle_tests(source);
        capture_gpu_isolation_tests(source);
        capture_combined_budget_test(source);
        capture_depth_resize_and_alias(source);
        capture_resize_peak_budget(source);
        textureless_capture_resize_then_initialize(wasm);
        lifecycle_depth_resize(wasm);
        lifecycle_depth_resize_budget(wasm);
        capture_depth_peak_boundary(source);
        TargetImage target(32, 32);
        const TargetImage resized(48, 24);
        TargetImage clipped(32, 32);
        const TargetImage faultTarget(32, 32);
        TargetImage healthy_target(32, 32);
        CHECK(target.valid && resized.valid && clipped.valid && faultTarget.valid &&
              healthy_target.valid);
        if (!target.valid || !resized.valid || !clipped.valid || !faultTarget.valid ||
            !healthy_target.valid)
            return false;

        Instance primary;
        Instance sibling;
        CHECK(primary.initialize(program, 32, 32, error));
        CHECK(sibling.initialize(program, 32, 32, error));
        if (g_failures) return false;
        const auto red = bank(1.F, 0.F, 0.F);
        const auto green = bank(0.F, 1.F, 0.F);
        const auto blue = bank(0.F, 0.F, 1.F);

        // Pre-paint only stages guest data: it cannot upload or publish a receipt.
        target.fill(OLD_PIXEL);
        const unsigned beforeFirstDraw = upload_probe::calls;
        const auto tick1 = observation(1, Event::Open);
        CHECK(observe_project(primary, tick1, red, error));
        const auto staged1 = primary.window_pose(WindowPoseSelection::Staged);
        CHECK(staged1 && staged1->tick == 1);
        CHECK(staged1 && staged1->pose.bounds[2] == 32.0);
        CHECK(primary.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(upload_probe::calls == beforeFirstDraw);
        CHECK(!render(primary, source, target, WindowDrawMode::Replay, 1, error));
        CHECK(!render(primary, source, target, WindowDrawMode::Owner, 0, error));
        CHECK(upload_probe::calls == beforeFirstDraw);
        CHECK(primary.window_pose(WindowPoseSelection::Staged) &&
              primary.window_pose(WindowPoseSelection::Staged)->tick == 1);
        CHECK(primary.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(pixel_is(target.pixel(8, 16), OLD_PIXEL, "unapproved stage leaves target untouched"));

        CHECK(render(primary, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(upload_probe::calls == beforeFirstDraw + 2);
        const auto committed1 = primary.window_pose(WindowPoseSelection::Committed);
        CHECK(committed1 && committed1->tick == 1);
        CHECK(committed1 &&
              std::abs(committed1->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED, EVENT_SEED), 1)) < 0.0001F);
        CHECK(pixel_is(
            target.pixel(8, 16), {128, 0, 0, 128}, "first authorized owner commits stage one"));
        CHECK(pixel_is(target.pixel(24, 16), {0, 0, 0, 0}, "first stage leaves right side clear"));

        // Duplicate ownership is idempotent: no second upload and no guest step.
        const float committedProgress = committed1 ? committed1->pose.progress : 0.F;
        CHECK(render(primary, source, target, WindowDrawMode::Owner, 1, error));
        CHECK(upload_probe::calls == beforeFirstDraw + 2);
        const auto duplicate = primary.window_pose(WindowPoseSelection::Committed);
        CHECK(duplicate && duplicate->tick == 1 && duplicate->pose.progress == committedProgress);

        // Stage a different event bank, then deliberately miss its owner draw.
        const auto tick2 = observation(2, Event::Move);
        CHECK(observe_project(primary, tick2, green, error));
        const auto staged2 = primary.window_pose(WindowPoseSelection::Staged);
        CHECK(staged2 && staged2->tick == 2);
        CHECK(staged2 && staged2->pose.bounds[2] == 33.0);
        CHECK(staged2 &&
              std::abs(staged2->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED, EVENT_SEED), 2)) < 0.0001F);
        CHECK(upload_probe::calls == beforeFirstDraw + 2);
        target.fill(OLD_PIXEL);
        CHECK(render(primary, source, target, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            target.pixel(8, 16), {128, 0, 0, 128}, "missed draw replays committed event bank"));
        CHECK(pixel_is(
            target.pixel(16, 16), {0, 0, 0, 0}, "missed draw does not publish pending geometry"));

        // A differently sized capture replays the committed receipt, not the pending one.
        resized.fill(OLD_PIXEL);
        CHECK(render(primary, source, resized, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            resized.pixel(12, 12), {128, 0, 0, 128}, "resized replay retains committed values"));
        CHECK(primary.window_pose(WindowPoseSelection::Staged) == staged2);
        CHECK(upload_probe::calls == beforeFirstDraw + 2);

        // A newer observe replaces the missed stage without consuming it during replay.
        const auto tick3 = observation(3, Event::Move);
        CHECK(observe_project(primary, tick3, green, error));
        const auto staged3 = primary.window_pose(WindowPoseSelection::Staged);
        CHECK(staged3 && staged3->tick == 3);
        CHECK(staged3 && staged3->pose.bounds[2] == 33.0);
        CHECK(staged3 &&
              std::abs(staged3->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED, EVENT_SEED), 3)) < 0.0001F);
        CHECK(upload_probe::calls == beforeFirstDraw + 2);
        CHECK(!render(primary, source, target, WindowDrawMode::Owner, 2, error));
        CHECK(upload_probe::calls == beforeFirstDraw + 2);
        CHECK(primary.window_pose(WindowPoseSelection::Committed) &&
              primary.window_pose(WindowPoseSelection::Committed)->tick == 1);
        CHECK(primary.window_pose(WindowPoseSelection::Staged) &&
              primary.window_pose(WindowPoseSelection::Staged)->tick == 3);
        CHECK(render(primary, source, resized, WindowDrawMode::Replay, 1, error));
        CHECK(pixel_is(
            resized.pixel(12, 12), {128, 0, 0, 128}, "replay after replacement remains committed"));
        CHECK(upload_probe::calls == beforeFirstDraw + 2);

        // Clear the complete private target before constraining the raster to its clip.
        const Clip ownerClip{0, 0, 16, 32};
        clipped.fill(OLD_PIXEL);
        clipped.target.private_clip = ownerClip;
        target.target.private_clip = ownerClip;
        CHECK(render(primary, source, clipped, WindowDrawMode::Owner, 3, error));
        const auto committed3 = primary.window_pose(WindowPoseSelection::Committed);
        CHECK(committed3 && committed3->tick == 3);
        CHECK(committed3 && staged3 && committed3->pose.progress == staged3->pose.progress);
        CHECK(upload_probe::calls == beforeFirstDraw + 4);
        CHECK(pixel_is(clipped.pixel(14, 16), {0, 255, 0, 255}, "geometry inside private clip"));
        CHECK(pixel_is(
            clipped.pixel(24, 16), {0, 0, 0, 0}, "clip clears old pixels outside geometry"));
        CHECK(
            pixel_is(clipped.pixel(2, 16), {0, 0, 0, 0}, "clip clears empty pixels inside target"));
        CHECK(render(primary, source, target, WindowDrawMode::Owner, 3, error));
        CHECK(upload_probe::calls == beforeFirstDraw + 4);
        CHECK(pixel_is(
            target.pixel(14, 16), {0, 255, 0, 255}, "duplicate owner retains newest event bank"));
        CHECK(pixel_is(
            target.pixel(24, 16), {0, 0, 0, 0}, "duplicate owner reuses its committed clip"));
        CHECK(primary.window_pose(WindowPoseSelection::Committed) &&
              primary.window_pose(WindowPoseSelection::Committed)->pose.progress ==
                  (committed3 ? committed3->pose.progress : -1.F));

        auto bypass_tick = observation(4, Event::Move);
        bypass_tick.flags |= HyprimateWindowWorkspaceBypass;
        CHECK(observe_only(primary, bypass_tick, green, error));
        CHECK(primary.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(observe_only(primary, observation(5, Event::Close), green, error));
        CHECK(primary.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(observe_project(primary, observation(6, Event::Move), green, error));
        const auto afterCloseStage = primary.window_pose(WindowPoseSelection::Staged);
        CHECK(afterCloseStage && afterCloseStage->tick == 6 &&
              afterCloseStage->pose.bounds[2] == 35.0);

        // A second Store starts its own solver/RNG and uses its own compatible event bank.
        const auto siblingTick = observation(1, Event::Open, ACQUISITION_SEED + 1, EVENT_SEED + 2);
        CHECK(observe_project(sibling, siblingTick, blue, error));
        const auto siblingStage = sibling.window_pose(WindowPoseSelection::Staged);
        CHECK(siblingStage && siblingStage->tick == 1);
        CHECK(siblingStage && siblingStage->pose.bounds[2] == 32.0);
        CHECK(siblingStage &&
              std::abs(siblingStage->pose.progress -
                       expected_progress(initial_rng(ACQUISITION_SEED + 1, EVENT_SEED + 2), 1)) <
                  0.0001F);
        CHECK(render(sibling, source, healthy_target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(healthy_target.pixel(8, 16),
            {0, 0, 128, 128},
            "independent Store keeps its bank and step count"));
        CHECK(primary.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(primary.window_pose(WindowPoseSelection::Staged) == afterCloseStage);

        // The second of two staged-buffer uploads fails. The owner retires atomically,
        // restores incoming GLES bindings, and leaves another Store usable.
        Instance fault;
        Instance survivor;
        CHECK(fault.initialize(program, 32, 32, error));
        CHECK(survivor.initialize(program, 32, 32, error));
        CHECK(observe_project(fault, observation(1, Event::Open), red, error));
        CHECK(render(fault, source, faultTarget, WindowDrawMode::Owner, 1, error));
        CHECK(observe_project(fault, observation(2, Event::Move), green, error));
        faultTarget.fill(OLD_PIXEL);
        GLuint sentinel_buffer = 0;
        glGenBuffers(1, &sentinel_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, sentinel_buffer);
        glBufferData(GL_ARRAY_BUFFER, 16, nullptr, GL_STATIC_DRAW);
        glBindFramebuffer(GL_FRAMEBUFFER, healthy_target.target.framebuffer);
        GLint prior_array = 0, prior_framebuffer = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prior_array);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prior_framebuffer);
        GLint prior_active_texture = 0, prior_texture = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prior_active_texture);
        glActiveTexture(GL_TEXTURE3);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prior_texture);
        GLuint sentinel_texture = 0;
        glGenTextures(1, &sentinel_texture);
        glBindTexture(GL_TEXTURE_2D, sentinel_texture);
        CHECK(glGetError() == GL_NO_ERROR);
        upload_probe::armed_calls = 0;
        upload_probe::fail_second = true;
        const bool faultOwner = render(fault, source, faultTarget, WindowDrawMode::Owner, 2, error);
        CHECK(!faultOwner);
        CHECK(!upload_probe::fail_second);
        CHECK(upload_probe::armed_calls == 2);
        GLint restored_array = 0, restored_framebuffer = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &restored_array);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &restored_framebuffer);
        CHECK(restored_array == prior_array);
        CHECK(restored_framebuffer == prior_framebuffer);
        GLint restored_active_texture = 0, restored_texture = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &restored_active_texture);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &restored_texture);
        CHECK(restored_active_texture == GL_TEXTURE3);
        CHECK(restored_texture == static_cast<GLint>(sentinel_texture));
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(!render(fault, source, faultTarget, WindowDrawMode::Replay, 1, error));
        CHECK(fault.window_pose(WindowPoseSelection::Committed) == nullptr);
        CHECK(pixel_is(
            faultTarget.pixel(8, 16), OLD_PIXEL, "failed owner does not partially render"));

        CHECK(observe_project(survivor, observation(1, Event::Open), blue, error));
        CHECK(render(survivor, source, healthy_target, WindowDrawMode::Owner, 1, error));
        CHECK(pixel_is(healthy_target.pixel(8, 16),
            {0, 0, 128, 128},
            "upload fault leaves sibling Store healthy"));
        glDeleteBuffers(1, &sentinel_buffer);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prior_texture));
        glDeleteTextures(1, &sentinel_texture);
        glActiveTexture(static_cast<GLenum>(prior_active_texture));
        CHECK(glGetError() == GL_NO_ERROR);
        lifecycle_output_layout(wasm);
        lifecycle_blur_replay(wasm);
        lifecycle_blur_pair_pose(wasm);
        lifecycle_blur_worker_pair(workerWasm, closeWasm);
        lifecycle_private_intermediates(wasm);
        lifecycle_transient_resize(wasm);
        lifecycle_output_depth(wasm, source);
        lifecycle_final_depth_shared(wasm, source);
        lifecycle_block_destination_over(wasm);
        snapshot_affine(wasm, source, healthy_target);
        independent_rounding(wasm, source);
        lower_scene_input(wasm, source, healthy_target);
        canonical_receipt_policy();
        cropped_receipt_viewport(wasm, source);
        physical_viewport_replay(wasm, source);
        lifecycle_input_projection(wasm, source);
        clipped_receipt_point_raster(wasm, source);
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        diagnostic_committed_replay(wasm, source);
        diagnostic_solver_trials(wasm, source);
#endif
        owned_update_tail(wasm, source, healthy_target);
        owned_field_feedback(wasm, source, healthy_target, backend);
        first_owner_extent(wasm);
        worker_lifecycle(workerWasm, backend);
        open_worker_host_drive(workerWasm);
        open_worker_preparation_backpressure(workerWasm);
        v3_open_skips_nondrawable_publications(closeWasm);
        v3_worker_move_resize_admission(closeWasm);
        v3_normalized_indexed_motion(closeWasm);
        v3_motion_backpressure(closeWasm);
        v3_worker_edge_admission(closeWasm);
        v3_worker_obstacle_admission(closeWasm);
        v3_open_close_host_adapter(closeWasm, backend);
        v3_older_confirmed_open_is_replayed(closeWasm);
        v3_checkpoint_pins_allow_open_progress(closeWasm);
        window_handoff_host_transfer(handoffWasm, workerWasm);
        static_indexed_prefix(wasm);
        worker_indexed_streams(workerWasm);
        return g_failures == 0;
    }
}  // namespace

int main(int argc, char *const *argv) {
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    const bool smokeDiagnostics =
        argc == 3 && (std::string_view(argv[1]) == "--smoke-diagnostics" ||
                         std::string_view(argv[1]) == "--smoke-live-off" ||
                         std::string_view(argv[1]) == "--smoke-live-on");
#else
    constexpr bool smokeDiagnostics = false;
#endif
    const bool requireEs30 = argc == 6 && std::string_view(argv[5]) == "--require-es30";
    if (!smokeDiagnostics && ((argc != 5 && !requireEs30) || (argc == 6 && !requireEs30))) {
        std::fprintf(stderr,
            "usage: %s <guest.wasm> <worker-guest.wasm> <handoff-guest.wasm> <close-guest.wasm> "
            "[--require-es30]\n",
            argv[0]);
        return 2;
    }
    const gl_harness::CContext context(64, 64);
    if (!context.valid()) {
        std::fprintf(stderr, "SKIP: no GLES context\n");
        return 77;
    }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    if (smokeDiagnostics) {
        std::ifstream guest(argv[2], std::ios::binary);
        if (!guest) {
            std::fprintf(stderr, "cannot read lifecycle guest\n");
            return 1;
        }
        const std::string wasm{
            std::istreambuf_iterator<char>{guest}, std::istreambuf_iterator<char>{}};
        if (wasm.empty()) return 1;
        SourceImage source;
        if (std::string_view(argv[1]) == "--smoke-diagnostics") {
            diagnostic_committed_replay(wasm, source);
            diagnostic_solver_trials(wasm, source);
        } else {
            smoke_live_timing(wasm, source, std::string_view(argv[1]) == "--smoke-live-on");
            capture_gpu_isolation_tests(source);
            smoke_close_capture_isolation(source, std::string_view(argv[1]) == "--smoke-live-on");
        }
        return g_failures == 0 ? 0 : 1;
    }
#endif
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (requireEs30 && (major != 3 || minor != 0)) {
        std::fprintf(stderr, "SKIP: test requires an actual GLES 3.0 context\n");
        return 77;
    }
    if (!requireEs30 && !(major > 3 || (major == 3 && minor >= 1))) {
        std::fprintf(stderr, "SKIP: native window compute proof requires GLES 3.1+\n");
        return 77;
    }
    std::fprintf(stderr, "%s | %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    const auto backend =
        requireEs30 ? hyprimate::compute::Backend::Slibs : hyprimate::compute::Backend::Native;
    return run(argv[1], argv[2], argv[3], argv[4], backend) ? 0 : 1;
}

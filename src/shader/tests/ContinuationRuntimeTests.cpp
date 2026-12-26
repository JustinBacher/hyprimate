#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"

using namespace hyprimate::shader;
namespace animation = hyprimate::animation;

namespace {
    int failures = 0;
    void check(bool value, const char *message) {
        if (!value) {
            std::fprintf(stderr, "FAIL: %s\n", message);
            ++failures;
        }
    }
    Pass cpu(const char *name, Phase phase) {
        Pass pass;
        pass.name = name;
        pass.cpu = name;
        pass.phase = phase;
        pass.clear = false;
        return pass;
    }
    Pass raster(const char *name) {
        Pass pass;
        pass.name = name;
        pass.phase = Phase::Render;
        pass.vertex = std::string(default_vertex());
        pass.fragment = "layout(location=0) out vec4 color; void main(){color=vec4(1,0,0,1);}";
        pass.outputs.push_back({ResourceKind::Output, 0, Side::Single});
        return pass;
    }
    Package package(std::string wasm) {
        Package result;
        result.version = 2;
        result.wasm = std::move(wasm);
        result.events = {Event::Open};
        result.window_lifecycle.emplace();
        result.passes = {cpu("begin", Phase::Initialize),
            cpu("observe", Phase::Update),
            cpu("project", Phase::Update),
            raster("window_draw"),
            cpu("consumer_init", Phase::Initialize),
            cpu("consumer_update", Phase::Update),
            raster("screen_draw")};
        ContinuationDeclaration decl;
        decl.id = "marks";
        decl.begin = 4;
        decl.end = 7;
        decl.max_draws = 1;
        decl.limits = {.stride = 4,
            .packet_records = 4,
            .tick_records = 16,
            .packet_bytes = 16,
            .tick_bytes = 64,
            .placements = 1ULL << 2};
        decl.lanes.push_back({.offset = 0, .kind = animation::RecordLaneKind::F32});
        decl.slices.push_back({ContinuationPlacement::PostWindows, 6, 7});
        result.continuations.push_back(std::move(decl));
        return result;
    }
    struct Image {
        GLuint texture = 0, framebuffer = 0;
        Image() {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 32, 32);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        }
        ~Image() {
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
        }
        Target target() const {
            return {.framebuffer = framebuffer, .texture = texture, .width = 32, .height = 32};
        }
        std::array<unsigned char, 4> pixel() const {
            std::array<unsigned char, 4> value{};
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, value.data());
            return value;
        }
    };
}  // namespace

int main(int argc, char *const *argv) {
    const bool es30 = argc == 3 && std::string_view(argv[2]) == "--require-es30";
    if (argc != 2 && !es30) return 2;
    const gl_harness::CContext context(32, 32);
    if (!context.valid()) return 77;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (es30 && (major != 3 || minor != 0)) return 77;
    std::ifstream file(argv[1], std::ios::binary);
    std::string wasm{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    check(!wasm.empty(), "guest fixture loaded");
    const auto guestWasm = wasm;
    auto spec = package(std::move(wasm));
    check(bool(validate_package(spec)), "continuation package validates");
    auto values = parameter_values(spec);
    Program program;
    std::string error;
    if (!values || !program.initialize_window(std::move(spec), *values, error, eglGetProcAddress)) {
        std::fprintf(stderr, "FAIL: preparing continuation: %s\n", error.c_str());
        return 1;
    }
    Instance consumer, sibling;
    check(consumer.initialize_continuation(program, 0, 32, 32, error), "consumer initializes");
    check(sibling.initialize_continuation(program, 0, 32, 32, error), "separate Store initializes");
    const Image scratch = Image();
    const Image candidate = Image();
    const Image other = Image();
    HyprimateContinuationScreenV1 screen{
        .tick = 1, .elapsed_s = 0, .delta_s = 0.016, .width = 32, .height = 32};
    const HyprimateContinuationOutputV1 output{
        .logical = {0, 0, 32, 32}, .scale = 1, .regular_scope = 1, .stream_seed = 1};
    float record = 1;
    const ContinuationInput input{.producer_token = 7,
        .progress = 0.5F,
        .scope_tag = 1,
        .records = std::as_bytes(std::span(&record, 1))};
    check(!consumer.initialize_continuation(program, 0, 32, 32, error),
        "consumer Store cannot be reinitialized in place");
    std::array<HyprimateContinuationDrawV1, 1> draws{};
    HyprimateContinuationFrameResultV1 result{};
    HyprimateContinuationNoticeV1 notice{.producer_token = 7,
        .revision = 1,
        .event_seed = 9,
        .scope_tag = 1,
        .kind = HyprimateContinuationInterrupted,
        .progress = 0.5F};
    const auto noticeSpan = std::span(&notice, 1);
    for (const std::size_t count : {511U, 512U, 513U, 768U}) {
        Instance bounded;
        check(bounded.initialize_continuation(program, 0, 32, 32, error),
            "notice boundary Store initializes");
        std::vector<HyprimateContinuationNoticeV1> batch(count, notice);
        check(bounded.update_continuation(screen,
                  output,
                  std::span(&input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  batch),
            "notice boundary batch is fully read despite overlapping reads");
    }
    {
        Instance bounded;
        check(bounded.initialize_continuation(program, 0, 32, 32, error),
            "notice overflow Store initializes");
        std::vector<HyprimateContinuationNoticeV1> batch(769, notice);
        check(!bounded.update_continuation(screen,
                  output,
                  std::span(&input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  batch),
            "769 notices are rejected");
        batch.pop_back();
        check(bounded.update_continuation(screen,
                  output,
                  std::span(&input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  batch),
            "overflow rejection leaves the Store usable at 768 notices");
    }
    {
        Instance unread;
        check(unread.initialize_continuation(program, 0, 32, 32, error),
            "unread notice Store initializes");
        std::vector<HyprimateContinuationNoticeV1> batch(513, notice);
        record = 4;
        check(!unread.update_continuation(screen,
                  output,
                  std::span(&input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  batch),
            "repeated reads cannot conceal an unread notice beyond 512");
        record = 1;
    }
    notice.progress = std::numeric_limits<float>::quiet_NaN();
    check(!consumer.update_continuation(screen,
              output,
              std::span(&input, 1),
              scratch.target(),
              result,
              draws,
              error,
              noticeSpan),
        "non-finite notice rejected without mutation");
    notice.progress = 0.5F;
    auto invalid_output = output;
    invalid_output.stream_seed = 0;
    check(!consumer.update_continuation(
              screen, invalid_output, std::span(&input, 1), scratch.target(), result, draws, error),
        "zero output partition seed rejected");
    check(consumer.update_continuation(screen,
              output,
              std::span(&input, 1),
              scratch.target(),
              result,
              draws,
              error,
              noticeSpan),
        "candidate update with ordered interruption notice");
    check(result.draw_count == 1 && draws[0].count == 3, "bounded result returned");
    check(!consumer.accept_continuation(1), "unaccounted candidate cannot commit");
    check(consumer.render_continuation(0, candidate.target(), error), "candidate draws privately");
    check(candidate.pixel()[0] == 255, "candidate raster contains expected pixels");
    check(!consumer.render_continuation(0, candidate.target(), error),
        "duplicate candidate draw denied");
    check(consumer.accept_continuation(1), "accounted candidate accepted");
    const auto before = consumer.statistics();
    check(!consumer.render_source_free(other.target(), false, error),
        "runtime replay cannot execute guest or raster");
    check(consumer.statistics().draws == before.draws &&
              consumer.statistics().update_passes == before.update_passes,
        "denied replay does not mutate simulation");
    screen.tick = 2;
    screen.elapsed_s = 0.016;
    invalid_output.stream_seed = 2;
    check(!consumer.update_continuation(
              screen, invalid_output, std::span(&input, 1), scratch.target(), result, draws, error),
        "partition stream seed cannot change within a Store");
    invalid_output = output;
    invalid_output.special_scope = 2;
    check(!consumer.update_continuation(
              screen, invalid_output, std::span(&input, 1), scratch.target(), result, draws, error),
        "new workspace authority cannot be attached to an existing Store");
    record = std::numeric_limits<float>::quiet_NaN();
    check(!consumer.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "NaN intake rejected");
    record = 1;
    check(consumer.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "valid second candidate");
    consumer.reject_continuation();
    screen.tick = 3;
    check(!consumer.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "rejected mutation retires Store");
    check(sibling.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "sibling Store remains independent");
    Instance trapped, malformed, bad_draw;
    check(trapped.initialize_continuation(program, 0, 32, 32, error), "trap fixture initializes");
    check(malformed.initialize_continuation(program, 0, 32, 32, error),
        "malformed fixture initializes");
    check(bad_draw.initialize_continuation(program, 0, 32, 32, error),
        "draw failure fixture initializes");
    record = 2;
    check(!trapped.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "guest trap rejects candidate");
    record = 1;
    check(!trapped.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "trapped consumer remains retired");
    record = 3;
    check(!malformed.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "reserved frame result rejects candidate");
    record = 1;
    check(bad_draw.update_continuation(
              screen, output, std::span(&input, 1), scratch.target(), result, draws, error),
        "draw failure candidate updates");
    const Target invalid{};
    check(!bad_draw.render_continuation(0, invalid, error), "invalid private target rejects draw");
    check(!bad_draw.accept_continuation(screen.tick), "failed candidate cannot promote");
    // A special-only or pinned partition must accept its own records and notices,
    // but must reject a regular tag before the guest can see it.
    for (const auto specialTag : {0U, 2U}) {
        Instance scoped;
        check(
            scoped.initialize_continuation(program, 0, 32, 32, error), "scoped Store initializes");
        auto facts = output;
        facts.regular_scope = 0;
        facts.special_scope = specialTag;
        check(!scoped.update_continuation(
                  screen, facts, std::span(&input, 1), scratch.target(), result, draws, error),
            "out-of-scope regular record rejected");
        auto scoped_input = input;
        auto scoped_notice = notice;
        scoped_input.scope_tag = scoped_notice.scope_tag = specialTag;
        check(!scoped.update_continuation(screen,
                  facts,
                  std::span(&scoped_input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  noticeSpan),
            "out-of-scope regular notice rejected");
        check(scoped.update_continuation(screen,
                  facts,
                  std::span(&scoped_input, 1),
                  scratch.target(),
                  result,
                  draws,
                  error,
                  std::span(&scoped_notice, 1)),
            "own scoped record and notice reach guest");
    }
    // Per-buffer vertex prefixes: two buffers with unequal requirements,
    // uploaded in both orders, plus an unrelated short upload.
    {
        auto vertex_spec = package(guestWasm);
        vertex_spec.buffers = {{.name = "vertices", .bytes = 48},
            {.name = "offset_vertices", .bytes = 96},
            {.name = "unrelated", .bytes = 16}};
        vertex_spec.meshes = {{.name = "vertex_prefix",
            .count = 3,
            .attributes = {{.location = 0,
                               .components = 2,
                               .stride = 8,
                               .buffer = {ResourceKind::Buffer, 0, Side::Single}},
                {.location = 1,
                    .components = 1,
                    .stride = 16,
                    .offset = 4,
                    .buffer = {ResourceKind::Buffer, 1, Side::Single}}}}};
        vertex_spec.passes[5].cpu = "vertex_prefix_update";
        vertex_spec.passes[5].outputs = {{ResourceKind::Buffer, 0, Side::Single},
            {ResourceKind::Buffer, 1, Side::Single},
            {ResourceKind::Buffer, 2, Side::Single}};
        vertex_spec.passes[6].mesh = 0;
        vertex_spec.passes[6].vertex = R"(
layout(location=0) in vec2 vertex_value;
layout(location=1) in float offset_value;
out vec2 hypr_uv;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    hypr_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, vertex_value.x + offset_value, 1.0);
})";
        vertex_spec.passes[6].fragment =
            "layout(location=0) out vec4 color;"
            "void main(){color=vec4(hypr_uv.x > -1.0 ? 1.0 : 0.0, 0, 0, 1);}";
        check(bool(validate_package(vertex_spec)), "vertex prefix package validates");
        auto vertex_values = parameter_values(vertex_spec);
        Program vertex_program;
        const bool vertexProgramOk =
            vertex_values && vertex_program.initialize_window(
                                 std::move(vertex_spec), *vertex_values, error, eglGetProcAddress);
        if (!vertexProgramOk)
            std::fprintf(stderr, "FAIL: vertex prefix program initializes: %s\n", error.c_str());
        check(vertexProgramOk, "vertex prefix program initializes");
        struct Scenario {
            float record;
            bool accepted;
            const char *message;
        };
        for (const auto scenario :
            std::array<Scenario, 7>{{{10, true, "exact prefixes in upload order draw"},
                {11, true, "exact prefixes in reverse upload order draw"},
                {12, false, "short first buffer rejected despite sufficient later upload"},
                {13, false, "short first buffer rejected when uploaded last"},
                {14, false, "offset/stride requirement rejects short second buffer"},
                {15, true, "full uploads draw"},
                {16, false, "empty first buffer prefix rejects draw"}}}) {
            Instance vertex;
            check(vertex.initialize_continuation(vertex_program, 0, 32, 32, error),
                "vertex prefix Store initializes");
            record = scenario.record;
            const bool updated = vertex.update_continuation(
                screen, output, std::span(&input, 1), scratch.target(), result, draws, error);
            if (updated != scenario.accepted) {
                std::fprintf(stderr, "FAIL: %s: %s\n", scenario.message, error.c_str());
                ++failures;
            }
            if (updated)
                check(vertex.render_continuation(0, candidate.target(), error),
                    "accepted vertex prefix draws");
        }
        record = 1;
    }
    // A declaration's own ping-pong texture advances once per tick on the GPU,
    // persists between ticks and never advances while drawing.
    {
        auto gpu_spec = package(guestWasm);
        gpu_spec.textures = {{.name = "gas",
            .size = {.scale = {0.5F, 0.5F}},
            .format = Format::RGBA16F,
            .ping_pong = true}};
        Pass advect;
        advect.name = "advect";
        advect.phase = Phase::Update;
        advect.vertex = std::string(default_vertex());
        advect.fragment = R"(
uniform highp sampler2D previous;
layout(location=0) out highp vec4 color;
void main() { color = texture(previous, hypr_uv) + vec4(0.0625); })";
        advect.inputs = {{"previous", {ResourceKind::Texture, 0, Side::Read}}};
        advect.outputs = {{ResourceKind::Texture, 0, Side::Write}};
        advect.iterations = 4;
        advect.clear = false;
        gpu_spec.passes.insert(gpu_spec.passes.begin() + 6, advect);
        auto &screen_draw = gpu_spec.passes.back();
        screen_draw.fragment = R"(
uniform highp sampler2D gas;
layout(location=0) out vec4 color;
void main() { color = vec4(texture(gas, hypr_uv).x, 0, 0, 1); })";
        screen_draw.inputs = {{"gas", {ResourceKind::Texture, 0, Side::Read}}};
        auto &decl = gpu_spec.continuations.front();
        decl.end = 8;
        decl.slices = {{ContinuationPlacement::PostWindows, 7, 8}};
        const auto valid = validate_package(gpu_spec);
        if (!valid) std::fprintf(stderr, "GPU state package: %s\n", valid.error().c_str());
        check(bool(valid), "continuation with private GPU state validates");
        auto gpu_values = parameter_values(gpu_spec);
        Program gpu_program;
        const bool prepared =
            gpu_values && gpu_program.initialize_window(
                              std::move(gpu_spec), *gpu_values, error, eglGetProcAddress);
        if (!prepared) std::fprintf(stderr, "GPU state program: %s\n", error.c_str());
        check(prepared, "continuation with private GPU state prepares");
        Instance gpu;
        if (prepared) {
            check(gpu.initialize_continuation(gpu_program, 0, 32, 32, error),
                "GPU state Store initializes");
            auto tick = screen;
            for (unsigned step = 1; step <= 2; ++step) {
                tick.tick = step;
                tick.elapsed_s = 0.016 * step;
                const bool updated = gpu.update_continuation(
                    tick, output, std::span(&input, 1), scratch.target(), result, draws, error);
                if (!updated) std::fprintf(stderr, "GPU state tick: %s\n", error.c_str());
                check(updated, "GPU state advances with the tick");
                const auto passes = gpu.statistics().update_passes;
                check(gpu.render_continuation(0, candidate.target(), error), "GPU state draws");
                check(gpu.statistics().update_passes == passes, "drawing never advances GPU state");
                const auto pixel = candidate.pixel();
                check(std::abs(int(pixel[0]) - int(64 * step)) <= 1,
                    "texture state accumulates every iteration across ticks");
                check(gpu.accept_continuation(step), "GPU state tick accepted");
                check(!gpu.can_update_continuation_buffers(),
                    "GPU updates never take the buffer-only route");
            }
        }
    }
    return failures ? 1 : 0;
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>

#include "Check.hpp"
#include "ComputeTestResolver.hpp"
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"

// These executable-local hooks forward real commands, including the bad enum
// used to trigger a deterministic render-phase error on the driver.
namespace driver_probe {
    bool fail_draw = false, fail_format_probe = false, observe_feedback = false;
    unsigned draws_until_failure = 0, renderbuffers_until_failure = 0;
    bool capture_draw_framebuffer = false;
    GLint draw_framebuffer = 0;
    unsigned texture_calls = 0, large_textures = 0, buffer_calls = 0, binding_violations = 0;
    bool observe_3d = false;
    unsigned touches_3d = 0;
    unsigned program_deletes = 0, vao_deletes = 0;

    template <typename Proc>
    Proc resolve(const char *name) {
        const auto proc = reinterpret_cast<Proc>(eglGetProcAddress(name));
        if (proc == nullptr) {
            std::abort();
        }
        return proc;
    }

    GLint integer(GLenum property) {
        GLint value = 0;
        glGetIntegerv(property, &value);
        return value;
    }

    GLint binding(GLenum property, GLuint slot) {
        GLint value = 0;
        glGetIntegeri_v(property, slot, &value);
        return value;
    }
}  // namespace driver_probe

extern "C" void GL_APIENTRY glDeleteProgram(GLuint program) {
    static const auto DESTROY =
        driver_probe::resolve<decltype(&glDeleteProgram)>("glDeleteProgram");
    ++driver_probe::program_deletes;
    DESTROY(program);
}

extern "C" void GL_APIENTRY glDeleteVertexArrays(GLsizei count, const GLuint *arrays) {
    static const auto DESTROY_VALUE =
        driver_probe::resolve<decltype(&glDeleteVertexArrays)>("glDeleteVertexArrays");
    ++driver_probe::vao_deletes;
    DESTROY_VALUE(count, arrays);
}

extern "C" void GL_APIENTRY glGetIntegerv(GLenum pname, GLint *data) {
    static const auto GET = driver_probe::resolve<decltype(&glGetIntegerv)>("glGetIntegerv");
    if (driver_probe::observe_3d && pname == GL_TEXTURE_BINDING_3D) ++driver_probe::touches_3d;
    GET(pname, data);
}

extern "C" void GL_APIENTRY glBindTexture(GLenum target, GLuint texture) {
    static const auto BIND = driver_probe::resolve<decltype(&glBindTexture)>("glBindTexture");
    if (driver_probe::observe_3d && target == GL_TEXTURE_3D) ++driver_probe::touches_3d;
    BIND(target, texture);
}

extern "C" void GL_APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    static const auto DRAW = driver_probe::resolve<decltype(&glDrawArrays)>("glDrawArrays");
    const bool scheduledFailure =
        driver_probe::draws_until_failure && !--driver_probe::draws_until_failure;
    if (driver_probe::capture_draw_framebuffer)
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &driver_probe::draw_framebuffer);
    DRAW((std::exchange(driver_probe::fail_draw, false) || scheduledFailure) ? GLenum{GL_TEXTURE_2D}
                                                                             : mode,
        first,
        count);
}

extern "C" void GL_APIENTRY glTexStorage2D(
    GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height) {
    static const auto STORAGE = driver_probe::resolve<decltype(&glTexStorage2D)>("glTexStorage2D");
    ++driver_probe::texture_calls;
    driver_probe::large_textures += width > 1 || height > 1;
    STORAGE(target, levels, format, width, height);
}

extern "C" void GL_APIENTRY glBufferData(
    GLenum target, GLsizeiptr bytes, const void *data, GLenum usage) {
    static const auto STORAGE = driver_probe::resolve<decltype(&glBufferData)>("glBufferData");
    ++driver_probe::buffer_calls;
    STORAGE(target, bytes, data, usage);
}

extern "C" void GL_APIENTRY glRenderbufferStorage(
    GLenum target, GLenum format, GLsizei width, GLsizei height) {
    static const auto STORAGE =
        driver_probe::resolve<decltype(&glRenderbufferStorage)>("glRenderbufferStorage");
    auto &until_failure = driver_probe::renderbuffers_until_failure;
    if (!until_failure || --until_failure != 0) STORAGE(target, format, width, height);
}

extern "C" GLenum GL_APIENTRY glCheckFramebufferStatus(GLenum target) {
    static const auto CHECK_STATUS =
        driver_probe::resolve<decltype(&glCheckFramebufferStatus)>("glCheckFramebufferStatus");
    if (std::exchange(driver_probe::fail_format_probe, false)) {
        // Exercise the actual GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT path.
        glFramebufferTexture2D(target, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    }
    return CHECK_STATUS(target);
}

extern "C" void GL_APIENTRY glBeginTransformFeedback(GLenum mode) {
    using namespace driver_probe;
    static const auto BEGIN =
        resolve<decltype(&glBeginTransformFeedback)>("glBeginTransformFeedback");
    if (observe_feedback) {
        const auto dest = binding(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 0);
        binding_violations += dest == 0 || integer(GL_ARRAY_BUFFER_BINDING) != 0 ||
                              integer(GL_UNIFORM_BUFFER_BINDING) == dest;
        const auto slots = integer(GL_MAX_UNIFORM_BUFFER_BINDINGS);
        for (GLint i = 0; i < slots; ++i) {
            binding_violations += binding(GL_UNIFORM_BUFFER_BINDING, i) == dest;
        }
    }
    BEGIN(mode);
}

extern "C" void GL_APIENTRY glBindBufferRange(
    GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    using namespace driver_probe;
    static const auto BIND = resolve<decltype(&glBindBufferRange)>("glBindBufferRange");
    if (observe_feedback && target == GL_UNIFORM_BUFFER && buffer != 0) {
        binding_violations +=
            binding(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 0) == static_cast<GLint>(buffer);
    }
    BIND(target, index, buffer, offset, size);
}

extern "C" void GL_APIENTRY glVertexAttribPointer(GLuint index,
    GLint size,
    GLenum type,
    GLboolean normalized,
    GLsizei stride,
    const void *pointer) {
    using namespace driver_probe;
    static const auto ATTRIB = resolve<decltype(&glVertexAttribPointer)>("glVertexAttribPointer");
    if (observe_feedback) {
        const auto input = integer(GL_ARRAY_BUFFER_BINDING);
        binding_violations +=
            input != 0 && input == binding(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 0);
    }
    ATTRIB(index, size, type, normalized, stride, pointer);
}

namespace {
    using namespace hyprimate::shader;
    using Pixel = std::array<std::uint8_t, 4>;
    constexpr Ref OUTPUT{ResourceKind::Output, 0, Side::Single};
    constexpr Ref STATE_READ{ResourceKind::Texture, 0, Side::Read};
    constexpr Ref STATE_WRITE{ResourceKind::Texture, 0, Side::Write};
    constexpr Ref PARTICLE_READ{ResourceKind::Buffer, 0, Side::Read};
    constexpr Ref PARTICLE_WRITE{ResourceKind::Buffer, 0, Side::Write};

    GLint integer(GLenum property) {
        GLint value = 0;
        glGetIntegerv(property, &value);
        return value;
    }

    GLuint texture(
        unsigned width, unsigned height, const Pixel *pixels = nullptr, GLenum format = GL_RGBA8) {
        GLuint name = 0;
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (pixels) {
            glTexSubImage2D(
                GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
        return name;
    }

    struct Layers {
        Source source;
        Target target;

        Layers(unsigned width,
            unsigned height,
            unsigned source_width = 1,
            unsigned source_height = 1,
            const Pixel *pixels = nullptr) {
            const Pixel solid{255, 255, 255, 255};
            source = {texture(source_width, source_height, pixels ? pixels : &solid),
                source_width,
                source_height};
            target = {0, texture(width, height), width, height};
            glGenFramebuffers(1, &target.framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        }

        ~Layers() {
            glDeleteFramebuffers(1, &target.framebuffer);
            glDeleteTextures(1, &target.texture);
            glDeleteTextures(1, &source.texture);
        }
    };

    Pixel pixel(const Target &target, int x, int y, GLenum slot = GL_COLOR_ATTACHMENT0) {
        const auto before = integer(GL_READ_FRAMEBUFFER_BINDING);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
        const auto readSlot = integer(GL_READ_BUFFER);
        glReadBuffer(slot);
        Pixel value{};
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, value.data());
        glReadBuffer(readSlot);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, before);
        return value;
    }

    bool near(Pixel actual, Pixel wanted) {
        for (std::size_t i = 0; i < actual.size(); ++i) {
            const int difference = static_cast<int>(actual[i]) - static_cast<int>(wanted[i]);
            if (difference < -1 || difference > 1) {
                (void)std::fprintf(stderr,
                    "pixel (%u,%u,%u,%u), wanted (%u,%u,%u,%u)\n",
                    unsigned{actual[0]},
                    unsigned{actual[1]},
                    unsigned{actual[2]},
                    unsigned{actual[3]},
                    unsigned{wanted[0]},
                    unsigned{wanted[1]},
                    unsigned{wanted[2]},
                    unsigned{wanted[3]});
                return false;
            }
        }
        return true;
    }

    bool checked(bool result, const std::string &error) {
        if (!result) {
            (void)std::fprintf(stderr, "%s\n", error.c_str());
        }
        CHECK(result);
        return result;
    }

    Pass raster(std::string name, std::string fragment, std::vector<Ref> outputs = {OUTPUT}) {
        Pass pass;
        pass.name = std::move(name);
        pass.vertex = default_vertex();
        pass.fragment = std::move(fragment);
        pass.outputs = std::move(outputs);
        return pass;
    }

    Package simple(std::string fragment = R"(
layout(location=0) out vec4 color;
void main() { color = hypr_sample_source(hypr_window_uv()); }
)") {
        Package package;
        package.passes.push_back(raster("render", std::move(fragment)));
        return package;
    }

    void cloned_raster_passes_share_link_but_not_placement_uniforms() {
        // Screen-layer duplication clones draw passes verbatim apart from
        // their names (render@under_owner / render@post_windows here). Both
        // clones must draw with the placement of the render executing them,
        // while sharing the single linked program.
        Layers layers(64, 64);
        Package package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    vec2 uv = hypr_physical_window_uv();
    color = vec4(uv.x >= 0.0 && uv.x < 1.0 ? 0.25 : 0.0,
                 uv.y >= 0.0 && uv.y < 1.0 ? 0.25 : 0.0, 0.0, 0.5);
}
)");
        package.version = 2;
        package.passes.front().blend = BlendMode::Premultiplied;
        auto clone = package.passes.front();
        clone.name = "render@post_windows";
        clone.blend = BlendMode::Premultiplied;
        clone.clear = false;
        package.passes.push_back(std::move(clone));
        Program program;
        Instance instance, other;
        std::string error;
        if (!checked(program.initialize(package, {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 64, 64, error), error) ||
            !checked(other.initialize(program, 64, 64, error), error))
            return;
        const auto renderAt = [&](Instance &executing, float source_x, float source_y) {
            layers.target.physical_placement =
                PhysicalPlacement{{0.F, 0.F}, {source_x, source_y, 439.F, 299.F}};
            return checked(executing.render(layers.source, layers.target, true, error), error);
        };
        // Each placement is drawn; the chosen pixel must reflect the active placement.
        if (renderAt(instance, 0.5F, 0.5F)) {
            CHECK(near(pixel(layers.target, 0, 0), {96, 96, 0, 191}));
            CHECK(near(pixel(layers.target, 63, 63), {96, 96, 0, 191}));
        }
        if (renderAt(other, 30.5F, 30.5F)) {
            CHECK(near(pixel(layers.target, 0, 0), {0, 0, 0, 191}));
            CHECK(near(pixel(layers.target, 40, 40), {96, 96, 0, 191}));
        }
        if (renderAt(instance, 0.5F, 0.5F))
            CHECK(near(pixel(layers.target, 0, 0), {96, 96, 0, 191}));
        const auto beforeRelease = driver_probe::program_deletes;
        program.release();
        instance.release();
        other.release();
        CHECK(driver_probe::program_deletes - beforeRelease == 1);

        // Block-bearing passes never alias: each clone keeps its own link
        // and draws its own uniform-buffer values.
        const auto floats = [](std::array<float, 4> values) {
            Buffer buffer;
            buffer.bytes = sizeof(values);
            buffer.initial.resize(sizeof(values));
            std::memcpy(buffer.initial.data(), values.data(), sizeof(values));
            return buffer;
        };
        Package blocked;
        blocked.version = 2;
        blocked.buffers = {floats({0.25F, 0.F, 0.F, 0.5F}), floats({0.F, 0.25F, 0.F, 0.5F})};
        blocked.buffers[0].name = "red";
        blocked.buffers[1].name = "green";
        constexpr std::string_view blockedValue = R"(
layout(std140) uniform Data { vec4 value; };
layout(location=0) out vec4 color;
void main() { color = value; }
)";
        auto first = raster("blocked@under_owner", std::string{blockedValue});
        first.blocks = {{"Data", {ResourceKind::Buffer, 0}}};
        auto second = raster("blocked@post_windows", std::string{blockedValue});
        second.blocks = {{"Data", {ResourceKind::Buffer, 1}}};
        second.blend = BlendMode::Premultiplied;
        second.clear = false;
        blocked.passes = {std::move(first), std::move(second)};
        Program blocked_program;
        Instance blocked_instance;
        if (!checked(blocked_program.initialize(blocked, {}, error, eglGetProcAddress), error) ||
            !checked(blocked_instance.initialize(blocked_program, 64, 64, error), error))
            return;
        layers.target.physical_placement = std::nullopt;
        if (checked(blocked_instance.render(layers.source, layers.target, true, error), error))
            CHECK(near(pixel(layers.target, 0, 0), {32, 64, 0, 191}));
        const auto blockedBeforeRelease = driver_probe::program_deletes;
        blocked_program.release();
        blocked_instance.release();
        CHECK(driver_probe::program_deletes - blockedBeforeRelease == 2);
    }

    void physical_window_coordinates() {
        constexpr unsigned widthValue = 440, heightValue = 300;
        Layers layers(widthValue, heightValue);
        Program program;
        Instance instance;
        std::string error;
        auto package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    vec2 uv = hypr_physical_window_uv();
    color = vec4(uv.x >= 0.0 && uv.x < 1.0 ? 1.0 : 0.0,
                 uv.y >= 0.0 && uv.y < 1.0 ? 1.0 : 0.0, 0.0, 1.0);
}
)");
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, widthValue, heightValue, error), error))
            return;
        constexpr std::array<Pixel, widthValue * heightValue> untouched = [] {
            std::array<Pixel, widthValue * heightValue> pixels{};
            pixels.fill(Pixel{17, 29, 43, 255});
            return pixels;
        }();
        glBindTexture(GL_TEXTURE_2D, layers.target.texture);
        glTexSubImage2D(GL_TEXTURE_2D,
            0,
            0,
            0,
            widthValue,
            heightValue,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            untouched.data());
        const auto unchanged = [&] {
            CHECK((pixel(layers.target, 0, 0) == Pixel{17, 29, 43, 255}));
            CHECK((pixel(layers.target, 219, 149) == Pixel{17, 29, 43, 255}));
        };
        const auto reject = [&](std::optional<PhysicalPlacement> placement) {
            layers.target.physical_placement = placement;
            CHECK(!instance.render(layers.source, layers.target, true, error));
            unchanged();
        };
        reject(std::nullopt);
        reject(PhysicalPlacement{
            {std::numeric_limits<float>::infinity(), 0.F}, {0.F, 0.F, 439.F, 299.F}});
        reject(PhysicalPlacement{
            {0.F, 0.F}, {std::numeric_limits<float>::quiet_NaN(), 0.F, 439.F, 299.F}});
        reject(PhysicalPlacement{{0.F, 0.F}, {0.F, 0.F, 439.F, -1.F}});
        reject(PhysicalPlacement{{0.F, 0.F}, {0.F, 0.F, 0.F, 299.F}});
        layers.target.origin_x = 0;
        layers.target.origin_y = 0;
        layers.target.width = widthValue;
        layers.target.height = heightValue;
        layers.target.domain = {
            -float(0.5 / 439.0), -float(0.5 / 299.0), float(440.0 / 439.0), float(300.0 / 299.0)};
        layers.target.physical_placement =
            PhysicalPlacement{{0.F, 0.F}, {0.5F, 0.5F, 439.F, 299.F}};
        if (checked(instance.render(layers.source, layers.target, true, error), error)) {
            CHECK((pixel(layers.target, 0, 0) == Pixel{255, 255, 0, 255}));
            CHECK((pixel(layers.target, 438, 298) == Pixel{255, 255, 0, 255}));
            CHECK((pixel(layers.target, 439, 299) == Pixel{0, 0, 0, 255}));
            CHECK((pixel(layers.target, 439, 100) == Pixel{0, 255, 0, 255}));
            CHECK((pixel(layers.target, 100, 299) == Pixel{255, 0, 0, 255}));
        }

        // Offset viewport pixels retain absolute framebuffer coordinates.
        layers.target.origin_x = 5;
        layers.target.origin_y = 6;
        layers.target.width = 24;
        layers.target.height = 24;
        layers.target.physical_placement =
            PhysicalPlacement{{0.F, 0.F}, {5.5F, 6.5F, 439.F, 299.F}};
        if (checked(instance.render(layers.source, layers.target, true, error), error))
            CHECK((pixel(layers.target, 5, 6) == Pixel{255, 255, 0, 255}));

        // A-B-A on separate instances sharing one program catches stale placement uniforms.
        Instance other;
        if (!checked(other.initialize(program, widthValue, heightValue, error), error)) return;
        layers.target.origin_x = layers.target.origin_y = 0;
        layers.target.width = layers.target.height = 24;
        layers.target.physical_placement =
            PhysicalPlacement{{0.F, 0.F}, {0.5F, 0.5F, 439.F, 299.F}};
        if (checked(instance.render(layers.source, layers.target, true, error), error))
            CHECK((pixel(layers.target, 0, 0) == Pixel{255, 255, 0, 255}));
        layers.target.physical_placement =
            PhysicalPlacement{{0.F, 0.F}, {30.5F, 30.5F, 439.F, 299.F}};
        if (checked(other.render(layers.source, layers.target, true, error), error))
            CHECK((pixel(layers.target, 0, 0) == Pixel{0, 0, 0, 255}));
        layers.target.physical_placement =
            PhysicalPlacement{{0.F, 0.F}, {0.5F, 0.5F, 439.F, 299.F}};
        if (checked(instance.render(layers.source, layers.target, true, error), error))
            CHECK((pixel(layers.target, 0, 0) == Pixel{255, 255, 0, 255}));

        Package update = simple();
        update.passes.front().name = "physical_control_update";
        Texture state{.name = "state",
            .size = {},
            .format = Format::RGBA8,
            .linear = false,
            .image_width = 0,
            .image_height = 0,
            .image = {}};
        state.ping_pong = true;
        update.textures.push_back(std::move(state));
        update.passes.front().phase = Phase::Update;
        update.passes.front().outputs = {STATE_WRITE};
        update.passes.front().fragment = R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0.25, 0.0, 0.0, 1.0); }
)";
        update.passes.push_back(raster("physical_control_render", R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0.0, 0.25, 0.0, 1.0); }
)"));
        auto valid_update = update;
        update.passes.front().fragment = R"(
layout(location=0) out vec4 color;
void main() { color = vec4(hypr_physical_window_uv(), 0.0, 1.0); }
)";
        Program control, invalid;
        CHECK(checked(
            control.initialize(std::move(valid_update), {}, error, eglGetProcAddress), error));
        CHECK(!invalid.initialize(std::move(update), {}, error, eglGetProcAddress));
    }

    void immutable_half_float_sampling() {
        const Layers layers(1, 1);
        constexpr Ref table{ResourceKind::Texture, 0};
        // Distinguish sub-RGBA8 steps and make their average exactly representable in binary16.
        constexpr std::array<std::uint16_t, 16> texels{
            0x3400, 0, 0, 0x3c00, 0x3401, 0, 0, 0x3c00, 0x3403, 0, 0, 0x3c00, 0x3404, 0, 0, 0x3c00};
        for (const bool linear : {false, true}) {
            Package package;
            package.version = 2;
            Texture image{.name = "table",
                .size = {},
                .format = Format::RGBA16F,
                .linear = linear,
                .image_width = 2,
                .image_height = 2,
                .image = {}};
            image.image.resize(sizeof(texels));
            std::memcpy(image.image.data(), texels.data(), sizeof(texels));
            package.textures.push_back(std::move(image));
            auto draw = raster("sample",
                linear ? R"(
uniform highp sampler2D tableSampler;
layout(location=0) out vec4 color;
void main() {
    highp float value = (texture(tableSampler, vec2(0.5)).r - 0.25) * 1024.0;
    color = vec4(value, value, value, 1.0);
}
)"
                       : R"(
uniform highp sampler2D tableSampler;
layout(location=0) out vec4 color;
void main() {
    color = (vec4(texture(tableSampler, vec2(0.25, 0.25)).r,
                  texture(tableSampler, vec2(0.75, 0.25)).r,
                  texture(tableSampler, vec2(0.25, 0.75)).r,
                  texture(tableSampler, vec2(0.75, 0.75)).r) - 0.25) * 1024.0;
}
)");
            draw.inputs = {{"tableSampler", table}};
            package.passes.push_back(std::move(draw));
            Program program;
            Instance instance;
            std::string error;
            if (checked(
                    program.initialize(std::move(package), {}, error, eglGetProcAddress), error) &&
                checked(instance.initialize(program, 1, 1, error), error) &&
                checked(instance.render(layers.source, layers.target, true, error), error)) {
                CHECK(near(pixel(layers.target, 0, 0),
                    linear ? Pixel{128, 128, 128, 255} : Pixel{0, 64, 191, 255}));
            }
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void immutable_volume_sampling_and_host_state() {
        Layers layers(1, 1);
        constexpr Ref volume{ResourceKind::Texture, 0};
        constexpr Ref scratch{ResourceKind::Texture, 1};
        const auto makePackage = [&](bool linear) {
            Package package;
            package.version = 2;
            package.textures = {
                {.name = "volume",
                    .format = Format::R8,
                    .linear = linear,
                    .repeat = true,
                    .image_width = 2,
                    .image_height = 2,
                    .image_depth = 2,
                    .image = {0, 32, 64, 96, 128, 160, 192, 224}},
                {.name = "scratch", .lifetime = Lifetime::Transient},
            };
            auto seed = raster("seed",
                R"(
layout(location=0) out vec4 color;
void main() { color = hypr_sample_source(hypr_window_uv()); }
)",
                {scratch});
            auto draw = raster("volume",
                linear ? R"(
uniform highp sampler3D volumeSampler;
layout(location=0) out vec4 color;
void main() {
    color = vec4(texture(volumeSampler, vec3(0.5)).r,
                 texture(volumeSampler, vec3(1.0, 0.25, 0.25)).r,
                 texture(volumeSampler, vec3(0.25, 1.0, 0.25)).r,
                 texture(volumeSampler, vec3(0.25, 0.25, 1.0)).r);
}
)"
                       : R"(
uniform highp sampler3D volumeSampler;
layout(location=0) out vec4 color;
void main() {
    color = vec4(texture(volumeSampler, vec3(0.75, 0.25, 0.25)).r,
                 texture(volumeSampler, vec3(0.25, 0.75, 0.25)).r,
                 texture(volumeSampler, vec3(0.25, 0.25, 0.75)).r,
                 texture(volumeSampler, vec3(1.75, -0.25, 1.75)).r);
}
)");
            draw.inputs = {{"volumeSampler", volume}};
            package.passes = {std::move(seed), std::move(draw)};
            return package;
        };

        GLuint host3d[2]{}, sampler = 0, pbo = 0;
        glGenTextures(2, host3d);
        glGenSamplers(1, &sampler);
        glGenBuffers(1, &pbo);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, layers.source.texture);
        glBindTexture(GL_TEXTURE_3D, host3d[0]);
        glBindSampler(0, sampler);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, layers.target.texture);
        glBindTexture(GL_TEXTURE_3D, host3d[1]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
        glBufferData(GL_PIXEL_UNPACK_BUFFER, 256, nullptr, GL_STATIC_DRAW);
        constexpr std::array<GLenum, 6> properties{GL_UNPACK_ALIGNMENT,
            GL_UNPACK_ROW_LENGTH,
            GL_UNPACK_IMAGE_HEIGHT,
            GL_UNPACK_SKIP_PIXELS,
            GL_UNPACK_SKIP_ROWS,
            GL_UNPACK_SKIP_IMAGES};
        constexpr std::array<GLint, 6> values{8, 7, 9, 1, 2, 3};
        for (std::size_t i = 0; i < properties.size(); ++i) glPixelStorei(properties[i], values[i]);
        const auto stateIsPreserved = [&] {
            CHECK(integer(GL_ACTIVE_TEXTURE) == GL_TEXTURE3);
            CHECK(integer(GL_TEXTURE_BINDING_2D) == static_cast<GLint>(layers.target.texture));
            CHECK(integer(GL_TEXTURE_BINDING_3D) == static_cast<GLint>(host3d[1]));
            CHECK(integer(GL_PIXEL_UNPACK_BUFFER_BINDING) == static_cast<GLint>(pbo));
            for (std::size_t i = 0; i < properties.size(); ++i)
                CHECK(integer(properties[i]) == values[i]);
            glActiveTexture(GL_TEXTURE0);
            CHECK(integer(GL_TEXTURE_BINDING_2D) == static_cast<GLint>(layers.source.texture));
            CHECK(integer(GL_TEXTURE_BINDING_3D) == static_cast<GLint>(host3d[0]));
            CHECK(integer(GL_SAMPLER_BINDING) == static_cast<GLint>(sampler));
            glActiveTexture(GL_TEXTURE3);
        };
        for (const bool linear : {false, true}) {
            Program program;
            Instance instance;
            std::string error;
            const bool prepared =
                checked(
                    program.initialize(makePackage(linear), {}, error, eglGetProcAddress), error) &&
                checked(instance.initialize(program, 1, 1, error), error);
            stateIsPreserved();
            if (prepared) {
                Instance over_budget;
                CHECK(!over_budget.initialize(program, 1, 1, error, MAX_INSTANCE_BYTES - 7));
                CHECK(error.find("budget") != std::string::npos);
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                stateIsPreserved();
                CHECK(near(pixel(layers.target, 0, 0),
                    linear ? Pixel{112, 16, 32, 64} : Pixel{32, 64, 128, 224}));
            }
        }
        auto wrong_volume = makePackage(false);
        wrong_volume.passes.back().fragment = R"(
uniform highp sampler2D volumeSampler;
layout(location=0) out vec4 color;
void main() { color = texture(volumeSampler, vec2(0.5)); }
)";
        Program mismatch;
        std::string error;
        CHECK(!mismatch.initialize(std::move(wrong_volume), {}, error, eglGetProcAddress));
        CHECK(error.find("unsupported or unmapped uniform: volumeSampler") != std::string::npos);
        auto wrong_image = makePackage(false);
        wrong_image.textures[0].format = Format::RGBA8;
        wrong_image.textures[0].image_depth = 0;
        wrong_image.textures[0].image = std::vector<std::uint8_t>(16, 255);
        CHECK(!mismatch.initialize(std::move(wrong_image), {}, error, eglGetProcAddress));
        CHECK(error.find("unsupported or unmapped uniform: volumeSampler") != std::string::npos);
        stateIsPreserved();

        Program plain;
        Instance plain_instance;
        const auto before = driver_probe::touches_3d;
        driver_probe::observe_3d = true;
        const bool plainReady =
            checked(plain.initialize(simple(), {}, error, eglGetProcAddress), error) &&
            checked(plain_instance.initialize(plain, 1, 1, error), error);
        if (plainReady)
            CHECK(checked(plain_instance.render(layers.source, layers.target, true, error), error));
        driver_probe::observe_3d = false;
        CHECK(driver_probe::touches_3d == before);
        stateIsPreserved();
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (std::size_t i = 0; i < properties.size(); ++i)
            glPixelStorei(properties[i], i == 0 ? 4 : 0);
        glBindSampler(0, 0);
        glDeleteSamplers(1, &sampler);
        glDeleteBuffers(1, &pbo);
        glDeleteTextures(2, host3d);
        glActiveTexture(GL_TEXTURE0);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void workspace_views_are_borrowed_and_validated_before_ticks() {
        const Pixel red{200, 0, 0, 255}, green{0, 180, 0, 255};
        const GLuint redName = texture(1, 1, &red), greenName = texture(1, 1, &green);
        const Layers layers(1, 1);
        std::array<GLuint, WORKSPACE_VIEW_COUNT> views{};
        const auto before = workspace_view_index(false, WorkspaceView::BeforeWindows);
        const auto after = workspace_view_index(true, WorkspaceView::AfterWindows);
        views[before] = redName;
        views[after] = greenName;
        const Source source{.width = 1, .height = 1, .workspace_views = views};
        auto package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    float inputScale = hypr_progress >= 1.0 ? 1.0 / 16.0 : 1.0;
    color = vec4(texture(beforeView, hypr_uv).r * inputScale, texture(afterView, hypr_uv).g, hypr_progress, 1.0);
}
)");
        package.version = 2;
        package.events = {Event::Workspace};
        package.workspace_capture.profile = WorkspaceCaptureProfile::WindowCoverage;
        package.passes[0].inputs = {
            {"beforeView", {ResourceKind::WorkspaceView, static_cast<std::uint16_t>(before)}},
            {"afterView", {ResourceKind::WorkspaceView, static_cast<std::uint16_t>(after)}}};
        Program program;
        Instance instance;
        std::string error;
        auto unused = package;
        unused.passes[0].fragment =
            "layout(location=0) out vec4 color; void main(){color=vec4(1);}";
        Program unused_program;
        CHECK(!unused_program.initialize(std::move(unused), {}, error, eglGetProcAddress));
        if (checked(program.initialize(package, {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 1, 1, error), error)) {
            CHECK(!program.can_composite_direct());
            Frame frame;
            frame.tick = 1;
            frame.event = Event::Open;
            instance.advance(frame);
            CHECK(!instance.render(source, layers.target, true, error));
            CHECK(instance.statistics().draws == 0);
            frame.tick = 2;
            frame.event = Event::Workspace;
            frame.progress = 0.25F;
            instance.advance(frame);
            views[after] = 0;
            CHECK(!instance.render(source, layers.target, true, error));
            CHECK(instance.statistics().draws == 0);
            views[after] = redName;
            CHECK(!instance.render(source, layers.target, true, error));
            GLuint cube = 0;
            glGenTextures(1, &cube);
            glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
            views[after] = cube;
            glActiveTexture(GL_TEXTURE1);
            const auto activeBefore = integer(GL_ACTIVE_TEXTURE);
            const auto bindingBefore = integer(GL_TEXTURE_BINDING_2D);
            const auto framebufferBefore = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            CHECK(!instance.render(source, layers.target, true, error));
            CHECK(integer(GL_ACTIVE_TEXTURE) == activeBefore);
            CHECK(integer(GL_TEXTURE_BINDING_2D) == bindingBefore);
            CHECK(integer(GL_DRAW_FRAMEBUFFER_BINDING) == framebufferBefore);
            CHECK(instance.statistics().draws == 0);
            glDeleteTextures(1, &cube);
            glActiveTexture(GL_TEXTURE0);
            views[after] = greenName;
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            CHECK(near(pixel(layers.target, 0, 0), {200, 180, 64, 255}));
            frame.tick = 3;
            frame.event = Event::Open;
            instance.advance(frame);
            CHECK(checked(instance.render(source, layers.target, false, error), error));
            CHECK(!instance.render(source, layers.target, true, error));
            CHECK(near(pixel(layers.target, 0, 0), {200, 180, 64, 255}));

            frame.tick = 4;
            frame.event = Event::Workspace;
            frame.progress = 0.75F;
            instance.advance(frame);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, redName, 0);
            const auto drawsBeforeAlias = instance.statistics().draws;
            CHECK(!instance.render(source, layers.target, true, error));
            CHECK(instance.statistics().draws == drawsBeforeAlias);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
            CHECK(checked(instance.render(source, layers.target, false, error), error));
            CHECK(near(pixel(layers.target, 0, 0), {200, 180, 64, 255}));

            const GLuint depth = texture(1, 1, nullptr, GL_DEPTH_COMPONENT24);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
            views[before] = depth;
            CHECK(!instance.render(source, layers.target, true, error));
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            views[before] = redName;
            glDeleteTextures(1, &depth);
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            CHECK(near(pixel(layers.target, 0, 0), {200, 180, 191, 255}));
            const auto hdr = texture(1, 1, nullptr, GL_RGBA16F);
            const std::array<float, 4> highlight{12.F, .5F, 0.F, 1.F};
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, highlight.data());
            views[before] = hdr;
            frame.tick = 5;
            frame.progress = 1.F;
            instance.advance(frame);
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            CHECK(near(pixel(layers.target, 0, 0), {191, 180, 255, 255}));
            glDeleteTextures(1, &hdr);
        }
        glDeleteTextures(1, &redName);
        glDeleteTextures(1, &greenName);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void environment_borrows_only_nonaliased_images_and_clears_old_batches() {
        auto package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    // Deliberately read an unused element: a reused linked program may not
    // contain geometry from another instance or output.
    color = vec4(hypr_sample_wallpaper_original(vec2(.5)).r,
        hypr_interactions[4].x, float(hypr_interaction_count) * .25, 1.0);
}
)");
        package.events = {Event::Wallpaper};
        package.environment.original = true;
        package.environment.interactions = true;
        package.environment.settle_ms = 500;
        Program program;
        Instance instance, other;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 1, 1, error), error) ||
            !checked(other.initialize(program, 1, 1, error), error))
            return;
        Layers images{1, 1};
        std::array<Interaction, 2> records{};
        records[1][0][0] = .5F;
        images.source.environment.original = images.source.texture;
        images.source.environment.interactions = records;
        CHECK(checked(instance.render(images.source, images.target, true, error), error));
        CHECK(near(pixel(images.target, 0, 0), {255, 128, 128, 255}));
        images.source.environment.interactions = {};
        images.source.environment.original = 0;
        CHECK(checked(other.render(images.source, images.target, true, error), error));
        CHECK(near(pixel(images.target, 0, 0), {0, 0, 0, 255}));
        images.source.environment.original = images.target.texture;
        CHECK(!other.render(images.source, images.target, true, error));
        CHECK(near(pixel(images.target, 0, 0), {0, 0, 0, 255}));
    }

    void source_subrect_orientation_and_aliases() {
        const Pixel border{255, 0, 255, 255};
        const Pixel a{40, 10, 0, 128}, b{0, 60, 10, 96}, c{0, 0, 120, 160}, d{20, 20, 20, 64};
        const std::array<Pixel, 16> pixels{border,
            border,
            border,
            border,
            border,
            a,
            b,
            border,
            border,
            c,
            d,
            border,
            border,
            border,
            border,
            border};
        Layers layers(4, 2, 4, 4, pixels.data());
        layers.source.uv = {0.25F, 0.25F, 0.5F, 0.5F};
        layers.target.domain = {-0.5F, 0, 2, 1};
        std::string error;
        Program program;
        Instance instance;
        if (!checked(program.initialize(simple(), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 2, 2, error), error)) {
            return;
        }
        CHECK(!instance.render(layers.source, layers.target, false, error));
        CHECK(instance.statistics().draws == 0);

        // Borrow a target whose intended output route differs from the effect.
        // The second attachment must not be cleared or written, even across errors.
        const std::array<Pixel, 8> sentinel{b, b, b, b, b, b, b, b};
        const auto spare = texture(4, 2, sentinel.data());
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, spare, 0);
        const std::array<GLenum, 2> route{GL_NONE, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, route.data());
        if (checked(instance.render(layers.source, layers.target, true, error), error)) {
            CHECK(integer(GL_DRAW_BUFFER0) == GL_NONE);
            CHECK(integer(GL_DRAW_BUFFER1) == GL_COLOR_ATTACHMENT1);
            CHECK(near(pixel(layers.target, 0, 0), {}));
            CHECK(near(pixel(layers.target, 1, 0), a));
            CHECK(near(pixel(layers.target, 2, 0), b));
            CHECK(near(pixel(layers.target, 1, 1), c));
            CHECK(near(pixel(layers.target, 2, 1), d));
            CHECK(near(pixel(layers.target, 3, 1), {}));
            CHECK(near(pixel(layers.target, 1, 1, GL_COLOR_ATTACHMENT1), b));
        }
        CHECK(program.statistics().allocations == 0);
        CHECK(instance.statistics().allocations == 0);
        CHECK(instance.statistics().copy_bytes == 0);

        auto alias = layers.target;
        alias.texture = 0;  // No reliance on the supplied output texture name.
        const Source spareSource{spare, 4, 2};
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, spare, 0);
        CHECK(!instance.render(spareSource, alias, true, error));
        CHECK(error.find("alias") != std::string::npos);
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, layers.target.texture, 0);
        const GLenum colorZero = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &colorZero);  // Inactive attachment can still feed back.
        CHECK(!instance.render(spareSource, layers.target, true, error));
        CHECK(error.find("alias") != std::string::npos);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
        CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
        glDeleteTextures(1, &spare);
        CHECK(glGetError() == GL_NO_ERROR);
    }
    void named_source_sampling_preserves_crop_and_validation() {
        const Pixel poison{255, 0, 255, 255};
        const Pixel a{40, 10, 0, 128}, b{0, 60, 10, 96};
        const Pixel c{0, 0, 120, 160}, d{20, 20, 20, 64};
        const std::array<Pixel, 16> pixels{poison,
            poison,
            poison,
            poison,
            poison,
            a,
            b,
            poison,
            poison,
            c,
            d,
            poison,
            poison,
            poison,
            poison,
            poison};
        for (const bool named : {false, true}) {
            Layers layers(4, 2, 4, 4, pixels.data());
            auto package = named ? simple(R"(
uniform lowp sampler2D window_source;
layout(location=0) out vec4 color;
void main() { color = hypr_sample_source(window_source, hypr_window_uv()); }
)")
                                 : simple();
            if (named)
                package.passes[0].inputs.push_back({"window_source", {ResourceKind::Source}});
            Program program;
            Instance instance;
            std::string error;
            if (!checked(
                    program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
                !checked(instance.initialize(program, 4, 2, error), error))
                return;

            layers.source.uv = {.25F, .25F, .5F, .5F};
            layers.target.domain = {-.5F, 0, 2, 1};
            if (!checked(instance.render(layers.source, layers.target, true, error), error)) return;
            CHECK(near(pixel(layers.target, 0, 0), {}));
            CHECK(near(pixel(layers.target, 1, 0), a));
            CHECK(near(pixel(layers.target, 2, 0), b));
            CHECK(near(pixel(layers.target, 1, 1), c));
            CHECK(near(pixel(layers.target, 2, 1), d));
            CHECK(near(pixel(layers.target, 3, 1), {}));

            // A new crop on the same source must replace the previous metadata.
            layers.source.uv = {.25F, .25F, .25F, .5F};
            layers.target.domain = {0, 0, 1, 1};
            if (!checked(instance.render(layers.source, layers.target, true, error), error)) return;
            CHECK(near(pixel(layers.target, 0, 0), a));
            CHECK(near(pixel(layers.target, 3, 0), a));
            CHECK(near(pixel(layers.target, 0, 1), c));
            CHECK(near(pixel(layers.target, 3, 1), c));

            auto partial = layers.target;
            partial.origin_x = 1;
            partial.width = 2;
            partial.domain = {0, 0, 1, 1};
            layers.source.uv = {.5F, .25F, .25F, .5F};
            if (!checked(instance.render(layers.source, partial, true, error), error)) return;
            CHECK(near(pixel(layers.target, 0, 0), a));
            CHECK(near(pixel(layers.target, 1, 0), b));
            CHECK(near(pixel(layers.target, 2, 1), d));
            CHECK(near(pixel(layers.target, 3, 1), c));

            auto invalid = layers.source;
            invalid.texture = 0;
            CHECK(!instance.render(invalid, layers.target, true, error));
            CHECK(near(pixel(layers.target, 1, 0), b));
            CHECK(near(pixel(layers.target, 2, 1), d));
            auto alias = layers.source;
            alias.texture = layers.target.texture;
            alias.width = 4;
            alias.height = 2;
            alias.uv = {0, 0, 1, 1};
            CHECK(!instance.render(alias, layers.target, true, error));
            CHECK(near(pixel(layers.target, 1, 0), b));
            CHECK(near(pixel(layers.target, 2, 1), d));
        }
    }

    void full_source_edges_ignore_borrowed_sampler_state() {
        constexpr std::array<Pixel, 4> colors{
            {{128, 0, 0, 128}, {0, 128, 0, 128}, {0, 0, 128, 128}, {128, 128, 128, 128}}};
        constexpr std::array<float, 16> floats{
            .5F, 0, 0, .5F, 0, .5F, 0, .5F, 0, 0, .5F, .5F, .5F, .5F, .5F, .5F};
        for (const auto format : {GL_RGBA8, GL_RGBA16F}) {
            Layers layers(4, 4);
            glDeleteTextures(1, &layers.source.texture);
            layers.source.width = layers.source.height = 2;
            glGenTextures(1, &layers.source.texture);
            glBindTexture(GL_TEXTURE_2D, layers.source.texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, format, 2, 2);
            glTexSubImage2D(GL_TEXTURE_2D,
                0,
                0,
                0,
                2,
                2,
                GL_RGBA,
                format == GL_RGBA8 ? GL_UNSIGNED_BYTE : GL_FLOAT,
                format == GL_RGBA8 ? static_cast<const void *>(colors.data())
                                   : static_cast<const void *>(floats.data()));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            std::string error;
            Program program;
            Instance instance;
            auto package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    vec2 uv = (gl_FragCoord.xy - vec2(0.5)) * 0.5;
    if (hypr_target_size.x > 3.5) uv -= vec2(0.25);
    color = hypr_sample_source(uv);
}
)");
            if (!checked(
                    program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
                !checked(instance.initialize(program, 4, 4, error), error))
                return;
            layers.source.uv = {0, 0, 1, 1};
            layers.target.width = layers.target.height = 3;
            layers.target.domain = {-.25F, -.25F, 1.5F, 1.5F};
            if (!checked(instance.render(layers.source, layers.target, true, error), error))
                continue;
            GLint wrap_s = 0, wrap_t = 0, min_filter = 0, mag_filter = 0;
            glBindTexture(GL_TEXTURE_2D, layers.source.texture);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap_s);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrap_t);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &min_filter);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag_filter);
            CHECK(wrap_s == GL_REPEAT && wrap_t == GL_REPEAT);
            CHECK(min_filter == GL_NEAREST && mag_filter == GL_NEAREST);
            CHECK(near(pixel(layers.target, 0, 0), colors[0]));
            CHECK(near(pixel(layers.target, 2, 0), colors[1]));
            CHECK(near(pixel(layers.target, 0, 2), colors[2]));
            CHECK(near(pixel(layers.target, 2, 2), colors[3]));
            CHECK(near(pixel(layers.target, 1, 1), {64, 64, 64, 128}));
            layers.target.width = layers.target.height = 4;
            layers.target.domain = {-.5F, -.5F, 2, 2};
            if (!checked(instance.render(layers.source, layers.target, true, error), error))
                continue;
            for (int i = 0; i < 4; ++i) {
                CHECK(near(pixel(layers.target, i, 0), {}));
                CHECK(near(pixel(layers.target, i, 3), {}));
                CHECK(near(pixel(layers.target, 0, i), {}));
                CHECK(near(pixel(layers.target, 3, i), {}));
            }
            CHECK(near(pixel(layers.target, 1, 1), colors[0]));
            CHECK(near(pixel(layers.target, 2, 1), colors[1]));
            CHECK(near(pixel(layers.target, 1, 2), colors[2]));
            CHECK(near(pixel(layers.target, 2, 2), colors[3]));
        }
    }

    void borrowed_target_origin_clips_draw_and_clear() {
        const Layers layers(5, 5);
        constexpr std::array<GLfloat, 4> exterior{80.F / 255, 0, 0, 1};
        glClearBufferfv(GL_COLOR, 0, exterior.data());
        auto target = layers.target;
        target.width = 2;
        target.height = 2;
        target.origin_x = 2;
        target.origin_y = 1;
        auto region = simple(R"(
layout(location=0) out vec4 c;
void main() {
    if (hypr_uv.x > 0.5) discard;
    c = vec4(0, hypr_target_size.x/8.0, 0, 0.5);
}
)");
        region.passes[0].blend = BlendMode::Premultiplied;
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(region, {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 2, 2, error), error) ||
            !checked(instance.render(layers.source, target, true, error), error)) {
            return;
        }
        CHECK(near(pixel(layers.target, 2, 1), {0, 64, 0, 128}));
        CHECK(near(pixel(layers.target, 3, 2), {}));  // Discarded, but inside clear.
        CHECK(near(pixel(layers.target, 1, 1), {80, 0, 0, 255}));
        CHECK(near(pixel(layers.target, 2, 3), {80, 0, 0, 255}));
        CHECK(near(pixel(layers.target, 0, 0), {80, 0, 0, 255}));

        // Preserve the host's underlying pixels and blend an existing premultiplied color.
        glClearBufferfv(GL_COLOR, 0, exterior.data());
        region.passes[0].clear = false;
        CHECK(checked(program.initialize(std::move(region), {}, error, eglGetProcAddress), error));
        CHECK(checked(instance.initialize(program, 2, 2, error), error));
        CHECK(checked(instance.render(layers.source, target, true, error), error));
        CHECK(near(pixel(layers.target, 2, 1), {40, 64, 0, 255}));
        CHECK(near(pixel(layers.target, 3, 2), {80, 0, 0, 255}));

        // An explicitly private pooled target must not expose its old pixels
        // when a package blends or discards instead of clearing the target.
        target.clear_before_render = true;
        CHECK(checked(instance.render(layers.source, target, false, error), error));
        CHECK(near(pixel(layers.target, 2, 1), {0, 64, 0, 128}));
        CHECK(near(pixel(layers.target, 3, 2), {}));
        CHECK(near(pixel(layers.target, 0, 0), {80, 0, 0, 255}));

        auto layered = simple(R"(
layout(location=0) out vec4 c;
void main() {
    if (hypr_uv.x > 0.5) discard;
    c = vec4(0, 0.25, 0, 0.5);
}
)");
        auto overlay = raster("overlay", R"(
layout(location=0) out vec4 c;
void main() {
    if (hypr_uv.x > 0.5) discard;
    c = vec4(0, 0, 0.25, 0.5);
}
)");
        overlay.clear = false;
        overlay.blend = BlendMode::Premultiplied;
        layered.passes.push_back(std::move(overlay));
        CHECK(checked(program.initialize(std::move(layered), {}, error, eglGetProcAddress), error));
        CHECK(checked(instance.initialize(program, 2, 2, error), error));
        CHECK(checked(instance.render(layers.source, target, true, error), error));
        CHECK(near(pixel(layers.target, 2, 1), {0, 32, 64, 192}));
        CHECK(near(pixel(layers.target, 3, 2), {}));
        CHECK(near(pixel(layers.target, 0, 0), {80, 0, 0, 255}));
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void in_place_presentation_blends_only_damaged_pixels() {
        Layers layers(6, 4);
        constexpr std::array<GLfloat, 4> underlay{80.F / 255, 0, 0, 1};
        glClearBufferfv(GL_COLOR, 0, underlay.data());
        auto target = layers.target;
        target.origin_x = 1;
        target.origin_y = 1;
        target.width = 4;
        target.height = 2;
        const std::array clips{Clip{1, 1, 1, 2}, Clip{4, 2, 1, 1}};
        target.clips = clips;
        target.composite = true;
        Program program;
        Instance instance;
        std::string error;
        auto package = simple(R"(
layout(location=0) out vec4 color;
void main() {
    if (hypr_uv.x > .75) discard;
    color = hypr_sample_destination(hypr_uv) * .5;
}
)");
        auto overlay = raster("overlay", R"(
layout(location=0) out vec4 color;
void main() {
    if (hypr_uv.x > .75) discard;
    color = vec4(0.0, 0.0, .25, .5);
}
)");
        overlay.blend = BlendMode::Premultiplied;
        overlay.clear = false;
        package.passes.push_back(std::move(overlay));
        const Pixel green{0, 128, 0, 255};
        layers.source.destination_texture = texture(1, 1, &green);
        if (checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 2, error), error)) {
            auto alias = layers.source;
            alias.destination_texture = target.texture;
            CHECK(!instance.render(alias, target, true, error));
            CHECK(near(pixel(layers.target, 1, 1), {80, 0, 0, 255}));
            CHECK(checked(instance.render(layers.source, target, true, error), error));
            CHECK(near(pixel(layers.target, 1, 1), {20, 32, 64, 255}));
            CHECK(near(pixel(layers.target, 2, 1), {80, 0, 0, 255}));
            CHECK(near(pixel(layers.target, 4, 2), {80, 0, 0, 255}));
        }
        glDeleteTextures(1, &layers.source.destination_texture);
    }
    void empty_raster_pass_preserves_pixels_but_not_required_clears() {
        constexpr Ref scratch{ResourceKind::Texture, 0};
        Layers layers(2, 2);
        const auto emptyMesh = [](Package &package) {
            package.parameters = {{.name = "instances",
                .initial = {.type = ValueType::Int, .integer = 0},
                .minimum = 0,
                .maximum = 1}};
            package.meshes = {
                {.name = "empty", .count = 3, .instances = 1, .draw_instances_parameter = 0}};
        };
        for (const bool clear : {false, true}) {
            Package package;
            package.version = 2;
            package.textures = {{.name = "scratch", .lifetime = Lifetime::Transient}};
            emptyMesh(package);
            auto seed = raster("seed",
                R"(
layout(location=0) out vec4 color;
void main() { color = vec4(1,0,0,1); }
)",
                {scratch});
            auto empty = raster("empty",
                R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0,0,1,1); }
)",
                {scratch});
            empty.mesh = 0;
            empty.clear = clear;
            auto present = raster("present", R"(
uniform highp sampler2D saved;
layout(location=0) out vec4 color;
void main() { color = texture(saved,hypr_uv); }
)");
            present.inputs = {{"saved", scratch}};
            package.passes = {std::move(seed), std::move(empty), std::move(present)};
            Program program;
            Instance instance;
            std::string error;
            const Values values{package.parameters[0].initial};
            if (checked(program.initialize(std::move(package), values, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, 2, 2, error), error) &&
                checked(instance.render(layers.source, layers.target, true, error), error)) {
                const Pixel expected = clear ? Pixel{} : Pixel{255, 0, 0, 255};
                CHECK(near(pixel(layers.target, 0, 0), expected));
                CHECK(near(pixel(layers.target, 1, 1), expected));
            }
        }
        // A clear-only empty ping-pong write must still publish the cleared
        // bank. Both banks are seeded red first, so a missed flip would leave
        // the following read seeing red instead of transparent.
        {
            Package package;
            package.version = 2;
            package.textures = {
                {.name = "state", .lifetime = Lifetime::Transient, .ping_pong = true}};
            emptyMesh(package);
            const auto seedFragment = R"(
layout(location=0) out vec4 color;
void main() { color = vec4(1,0,0,1); }
)";
            auto seed_a = raster("seed_a", seedFragment, {STATE_WRITE});
            seed_a.clear = true;
            auto seed_b = raster("seed_b", seedFragment, {STATE_WRITE});
            seed_b.clear = true;
            auto empty = raster("empty",
                R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0,0,1,1); }
)",
                {STATE_WRITE});
            empty.mesh = 0;
            empty.clear = true;
            auto present = raster("present", R"(
uniform highp sampler2D saved;
layout(location=0) out vec4 color;
void main() { color = texture(saved,hypr_uv); }
)");
            present.inputs = {{"saved", STATE_READ}};
            package.passes = {
                std::move(seed_a), std::move(seed_b), std::move(empty), std::move(present)};
            Program program;
            Instance instance;
            std::string error;
            const Values values{package.parameters[0].initial};
            if (checked(program.initialize(std::move(package), values, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, 2, 2, error), error) &&
                checked(instance.render(layers.source, layers.target, true, error), error)) {
                CHECK(near(pixel(layers.target, 0, 0), {}));
                CHECK(near(pixel(layers.target, 1, 1), {}));
            }
        }
        // An empty final pass still clears an explicitly private pooled output,
        // whether the clear is explicit (pass.clear) or implicit
        // (clear_before_render), and a later nonempty pass still draws.
        for (const bool explicitClear : {true, false}) {
            auto package = simple(R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0,0,1,1); }
)");
            package.version = 2;
            emptyMesh(package);
            package.passes[0].mesh = 0;
            package.passes[0].clear = explicitClear;
            package.passes.push_back(raster("present", R"(
layout(location=0) out vec4 color;
void main() {
    if (hypr_uv.x > 0.5) discard;
    color = vec4(0,1,0,1);
}
)"));
            Program program;
            Instance instance;
            std::string error;
            layers.target.clear_before_render = !explicitClear;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
            constexpr std::array<GLfloat, 4> blue{0, 0, 1, 1};
            glClearBufferfv(GL_COLOR, 0, blue.data());
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, layers.source.texture);
            const auto activeBefore = integer(GL_ACTIVE_TEXTURE);
            const auto bindingBefore = integer(GL_TEXTURE_BINDING_2D);
            const auto framebufferBefore = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            const Values values{package.parameters[0].initial};
            if (checked(program.initialize(std::move(package), values, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, 2, 2, error), error) &&
                checked(instance.render(layers.source, layers.target, true, error), error)) {
                CHECK(integer(GL_ACTIVE_TEXTURE) == activeBefore);
                CHECK(integer(GL_TEXTURE_BINDING_2D) == bindingBefore);
                CHECK(integer(GL_DRAW_FRAMEBUFFER_BINDING) == framebufferBefore);
                CHECK(glGetError() == GL_NO_ERROR);
                CHECK(near(pixel(layers.target, 0, 0), {0, 255, 0, 255}));
                CHECK(near(pixel(layers.target, 1, 1), {}));
            }
            glActiveTexture(GL_TEXTURE0);
        }
    }

    void owned_texture_custom_blends_and_restore_state() {
        constexpr Ref scratch{ResourceKind::Texture, 0};
        struct Case {
            BlendMode mode;
            Pixel expected;
        };
        constexpr std::array cases{
            Case{BlendMode::Additive, {191, 127, 45, 255}},
            Case{BlendMode::DestinationIn, {84, 40, 10, 160}},
            Case{BlendMode::SourceIn, {114, 25, 12, 160}},
            Case{BlendMode::DestinationOver, {154, 105, 32, 224}},
            // MAX unions opacity rather than replacing or adding it; the zero-alpha
            // following draw leaves that union observable while still testing its RGB blend.
            Case{BlendMode::Maximum, {216, 160, 50, 192}},
        };
        const Layers layers(1, 1);
        for (const auto &test : cases) {
            Package package;
            package.version = 2;
            package.textures = {{.name = "scratch", .lifetime = Lifetime::Transient}};
            auto seed = raster("seed",
                R"(
layout(location=0) out vec4 color;
void main() { color = vec4(80.0,160.0,40.0,128.0)/255.0; }
)",
                {scratch});
            seed.clear = true;
            const bool maximum = test.mode == BlendMode::Maximum;
            auto custom = raster("custom",
                maximum ? R"(
layout(location=0) out vec4 color;
void main() { color = vec4(200.0,100.0,50.0,192.0)/255.0; }
)"
                        : R"(
layout(location=0) out vec4 color;
void main() { color = vec4(200.0,100.0,50.0,128.0)/255.0; }
)",
                {scratch});
            custom.clear = false;
            custom.blend = test.mode;
            auto following = raster("following",
                maximum ? R"(
layout(location=0) out vec4 color;
void main() { color = vec4(16.0,0.0,0.0,0.0)/255.0; }
)"
                        : R"(
layout(location=0) out vec4 color;
void main() { color = vec4(64.0,0.0,0.0,128.0)/255.0; }
)",
                {scratch});
            following.clear = false;
            following.blend = BlendMode::Premultiplied;
            auto present = raster("present", R"(
uniform highp sampler2D accumulated;
layout(location=0) out vec4 color;
void main() { color = texture(accumulated, hypr_uv); }
)");
            present.inputs = {{"accumulated", scratch}};
            package.passes = {
                std::move(seed), std::move(custom), std::move(following), std::move(present)};

            Program program;
            Instance instance;
            std::string error;
            if (!checked(
                    program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
                !checked(instance.initialize(program, 1, 1, error), error)) {
                continue;
            }
            glBlendFuncSeparate(
                GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA);
            glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT);
            glEnable(GL_BLEND);
            const std::array<GLint, 5> before{integer(GL_BLEND_SRC_RGB),
                integer(GL_BLEND_DST_RGB),
                integer(GL_BLEND_SRC_ALPHA),
                integer(GL_BLEND_DST_ALPHA),
                integer(GL_BLEND_EQUATION_RGB)};
            const auto beforeAlphaEquation = integer(GL_BLEND_EQUATION_ALPHA);
            CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
            CHECK(glIsEnabled(GL_BLEND));
            CHECK(integer(GL_BLEND_SRC_RGB) == before[0] && integer(GL_BLEND_DST_RGB) == before[1]);
            CHECK(integer(GL_BLEND_SRC_ALPHA) == before[2] &&
                  integer(GL_BLEND_DST_ALPHA) == before[3]);
            CHECK(integer(GL_BLEND_EQUATION_RGB) == before[4]);
            CHECK(integer(GL_BLEND_EQUATION_ALPHA) == beforeAlphaEquation);
            CHECK(near(pixel(layers.target, 0, 0), test.expected));
            glDisable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ZERO);
            glBlendEquation(GL_FUNC_ADD);
        }
        constexpr std::array alphaModes{
            BlendMode::DestinationIn, BlendMode::SourceIn, BlendMode::DestinationOver};
        for (const auto mode : alphaModes) {
            Package package;
            package.version = 2;
            package.textures = {{.name = "scratch", .lifetime = Lifetime::Transient}};
            auto narrow_output = raster("narrow",
                R"(
layout(location=0) out vec3 color;
void main() { color = vec3(0.25); }
)",
                {scratch});
            narrow_output.blend = mode;
            auto present = raster("present", R"(
uniform highp sampler2D sampleTexture;
layout(location=0) out vec4 color;
void main() { color = texture(sampleTexture, hypr_uv); }
)");
            present.inputs = {{"sampleTexture", scratch}};
            package.passes = {std::move(narrow_output), std::move(present)};
            Program program;
            std::string error;
            CHECK(!program.initialize(std::move(package), {}, error, eglGetProcAddress));
        }
        Package additive;
        additive.version = 2;
        additive.textures = {{.name = "scratch", .lifetime = Lifetime::Transient}};
        auto narrow_output = raster("narrow",
            R"(
layout(location=0) out vec3 color;
void main() { color = vec3(0.25); }
)",
            {scratch});
        narrow_output.blend = BlendMode::Additive;
        auto present = raster("present", R"(
uniform highp sampler2D sampleTexture;
layout(location=0) out vec4 color;
void main() { color = texture(sampleTexture, hypr_uv); }
)");
        present.inputs = {{"sampleTexture", scratch}};
        additive.passes = {std::move(narrow_output), std::move(present)};
        auto uninitialized_alpha = additive;
        auto alpha_consumer = raster("paint_mask",
            R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0.25, 0.25, 0.25, 1.0); }
)",
            {scratch});
        alpha_consumer.blend = BlendMode::SourceIn;
        alpha_consumer.clear = false;
        uninitialized_alpha.passes.insert(
            uninitialized_alpha.passes.begin() + 1, std::move(alpha_consumer));
        Program masked;
        std::string alpha_error;
        CHECK(
            !masked.initialize(std::move(uninitialized_alpha), {}, alpha_error, eglGetProcAddress));
        CHECK(alpha_error.find("require vec4 fragment outputs") != std::string::npos);
        Program additive_program;
        std::string additive_error;
        CHECK(checked(
            additive_program.initialize(std::move(additive), {}, additive_error, eglGetProcAddress),
            additive_error));
        CHECK(glGetError() == GL_NO_ERROR);
    }

    Package diffusion(int iterations = 2) {
        Package package;
        package.textures = {
            {.name = "state", .size = {.scale = {0.5F, 0.5F}}, .ping_pong = true},
            {.name = "scratchA", .lifetime = Lifetime::Transient},
            {.name = "scratchB", .lifetime = Lifetime::Transient},
            {.name = "art", .image_width = 1, .image_height = 1, .image = {76, 0, 0, 255}},
        };
        auto init = raster("init",
            R"(
layout(location=0) out vec4 color;
void main() { color = vec4(16.0/255.0,0,0,1); }
)",
            {STATE_WRITE});
        init.phase = Phase::Initialize;
        auto step = raster("step",
            R"(
uniform highp sampler2D previous;
layout(location=0) out vec4 color;
void main() {
    float v = texelFetch(previous, ivec2(gl_FragCoord.xy), 0).r;
    v += hypr_delta/float(hypr_iterations) + (1.0+float(hypr_iteration))/255.0;
    color = vec4(v, 0, 0, 1);
}
)",
            {STATE_WRITE});
        step.phase = Phase::Update;
        step.inputs.push_back({"previous", STATE_READ});
        step.iterations = iterations;
        constexpr Ref a{ResourceKind::Texture, 1}, b{ResourceKind::Texture, 2};
        auto mix = raster("mix",
            R"(
uniform highp sampler2D stateField;
uniform highp sampler2D artField;
layout(location=0) out vec4 a;
layout(location=1) out vec4 b;
void main() { a = texture(stateField, hypr_uv); b = texture(artField, hypr_uv); }
)",
            {a, b});
        mix.inputs = {{"stateField", STATE_READ}, {"artField", {ResourceKind::Texture, 3}}};
        auto draw = raster("draw", R"(
uniform highp sampler2D fieldA;
uniform highp sampler2D fieldB;
layout(location=0) out vec4 color;
void main() {
    color = vec4(texture(fieldA,hypr_uv).r, texture(fieldB,hypr_uv).r, hypr_delta, 1);
}
)");
        draw.inputs = {{"fieldA", a}, {"fieldB", b}};
        package.passes = {std::move(init), std::move(step), std::move(mix), std::move(draw)};
        return package;
    }

    void multipass_ticks_resize_and_independent_instances() {
        Layers layers(4, 4);
        auto package = diffusion();
        Program program;
        Instance a, b;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(a.initialize(program, 4, 4, error), error) ||
            !checked(b.initialize(program, 4, 4, error), error)) {
            return;
        }
        CHECK(program.statistics().allocated_bytes == 12);  // Two probe texels and the PNG.
        CHECK(program.statistics().upload_bytes == 4);
        CHECK(a.statistics().allocations == 4);
        CHECK(a.statistics().allocated_bytes == 160);
        const auto allocated = a.statistics().allocated_bytes;
        const auto output = [&](Instance &which, bool live, Pixel color) {
            if (checked(which.render(layers.source, layers.target, live, error), error)) {
                CHECK(near(pixel(layers.target, 0, 0), color));
                CHECK(near(pixel(layers.target, 3, 3), color));
            }
        };
        a.advance({.tick = 10, .delta = 40.F / 255});
        CHECK(!a.render(layers.source, layers.target, false, error));
        output(a, true, {59, 76, 40, 255});
        a.advance({.tick = 10, .delta = 1.F});
        output(a, true, {59, 76, 40, 255});
        a.advance({.tick = 11, .delta = 8.F / 255});
        a.advance({.tick = 12, .delta = 12.F / 255});
        a.advance({.tick = 11, .delta = 1.F});
        auto alias = layers.target;
        alias.texture = layers.source.texture;
        CHECK(!a.render(layers.source, alias, true, error));
        output(a, false, {59, 76, 40, 255});
        CHECK(a.statistics().update_passes == 2);
        output(a, true, {82, 76, 20, 255});
        CHECK(a.statistics().update_passes == 4);
        CHECK(a.statistics().initialize_passes == 1);
        CHECK(a.statistics().render_passes == 8);
        CHECK(a.statistics().draws == 13);
        CHECK(a.statistics().allocated_bytes == allocated);
        CHECK(a.statistics().upload_bytes == 0);
        CHECK(a.statistics().copy_bytes == 0);
        CHECK(!b.render(layers.source, layers.target, false, error));
        output(b, true, {16, 76, 0, 255});
        CHECK(checked(a.initialize(program, 4, 4, error), error));
        output(a, false, {82, 76, 20, 255});
        CHECK(!a.initialize(program, 8193, 4, error));
        output(a, false, {82, 76, 20, 255});
        CHECK(checked(a.initialize(program, 2, 2, error), error));
        CHECK(!a.render(layers.source, layers.target, false, error));
        output(a, true, {16, 76, 0, 255});
        CHECK(a.statistics().allocated_bytes == 40);
        Program odd_program;
        Instance odd;
        auto odd_package = diffusion(3);
        CHECK(checked(
            odd_program.initialize(std::move(odd_package), {}, error, eglGetProcAddress), error));
        CHECK(checked(odd.initialize(odd_program, 4, 4, error), error));
        odd.advance({.tick = 1, .delta = 20.F / 255});
        output(odd, true, {42, 76, 20, 255});
        CHECK(odd.statistics().update_passes == 3);
        CHECK(odd.statistics().initialize_passes == 1);
        a.release();
        CHECK(a.statistics().allocations == 0);
        CHECK(!a.render(layers.source, layers.target, true, error));
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void mutable_texture_capacity_reads_last_texel() {
        const Layers layers(4, 2);
        Package package;
        package.version = 2;
        package.textures = {{.name = "capacity", .size = {.scale = {2, 1}, .padding = {2, 0}}}};
        constexpr Ref capacity{ResourceKind::Texture, 0};
        auto initialize = raster("initialize",
            R"(
layout(location=0) out vec4 color;
void main() { color = vec4(gl_FragCoord.x / 10.0, gl_FragCoord.y / 2.0, 0.0, 1.0); }
)",
            {capacity});
        initialize.phase = Phase::Initialize;
        auto draw = raster("read_last", R"(
uniform highp sampler2D capacity;
layout(location=0) out vec4 color;
void main() { color = texelFetch(capacity, textureSize(capacity, 0) - ivec2(1), 0); }
)");
        draw.inputs.push_back({"capacity", capacity});
        package.passes = {std::move(initialize), std::move(draw)};
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error))
            return;
        const auto priorTextures = driver_probe::texture_calls;
        CHECK(!instance.initialize(program, 4096, 4, error));
        CHECK(driver_probe::texture_calls == priorTextures);
        CHECK(error.find("texture dimensions exceed") != std::string::npos);
        if (!checked(instance.initialize(program, 4, 2, error), error) ||
            !checked(instance.render(layers.source, layers.target, true, error), error)) {
            return;
        }
        CHECK(near(pixel(layers.target, 0, 0), {242, 191, 0, 255}));
        CHECK(glGetError() == GL_NO_ERROR);
    }
    void fixed_simulation_storage_survives_source_resize() {
        const Layers layers(4, 4);
        auto package = diffusion();
        package.textures[0].size = {2, 2};
        package.textures[1].size = package.textures[2].size = {4, 4};
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 4, 4, error), error))
            return;
        instance.advance({.tick = 1, .delta = 40.F / 255});
        CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
        CHECK(checked(instance.initialize(program, 6, 8, error), error));
        CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 2, 2), {59, 76, 40, 255}));
    }
    void source_free_transient_render_and_committed_replay() {
        GLuint output_texture = 0, framebuffer = 0;
        glGenTextures(1, &output_texture);
        glBindTexture(GL_TEXTURE_2D, output_texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output_texture, 0);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        const Target target{
            .framebuffer = framebuffer, .texture = output_texture, .width = 4, .height = 4};

        Package package;
        package.textures = {{.name = "state", .size = {}, .image = {}},
            {.name = "frame", .size = {}, .lifetime = Lifetime::Transient, .image = {}}};
        auto update = raster("update",
            R"(
layout(location=0) out vec4 color;
void main() { color = vec4(hypr_delta, hypr_elapsed, 0.5, 1.0); }
)",
            {{ResourceKind::Texture, 0}});
        update.phase = Phase::Update;
        auto material = raster("material",
            R"(
uniform highp sampler2D state;
layout(location=0) out vec4 color;
// This comment is not a hypr_sample_source call.
void main() { color = texelFetch(state, ivec2(0), 0); }
)",
            {{ResourceKind::Texture, 1}});
        material.inputs = {{"state", {ResourceKind::Texture, 0}}};
        auto draw = raster("draw", R"(
uniform highp sampler2D frame;
layout(location=0) out vec4 color;
void main() { color = texelFetch(frame, ivec2(0), 0); }
)");
        draw.inputs = {{"frame", {ResourceKind::Texture, 1}}};
        package.passes = {std::move(update), std::move(material), std::move(draw)};

        Program program;
        Instance instance;
        std::string error;
        if (checked(program.initialize(package, {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error)) {
            auto public_target = target;
            public_target.framebuffer = 0;
            public_target.texture = 0;
            CHECK(!instance.render_source_free(public_target, true, error));
            auto composite_target = target;
            composite_target.composite = true;
            CHECK(!instance.render_source_free(composite_target, true, error));
            auto blur_target = target;
            blur_target.blur_mask = true;
            CHECK(!instance.render_source_free(blur_target, true, error));
            instance.advance({.tick = 1, .elapsed = 0.25F, .delta = 0.25F});
            CHECK(checked(instance.render_source_free(target, true, error), error));
            const Pixel first{64, 64, 128, 255};
            CHECK(near(pixel(target, 0, 0), first));
            CHECK(near(pixel(target, 3, 3), first));

            instance.advance({.tick = 2, .elapsed = 0.75F, .delta = 0.5F});
            CHECK(checked(instance.render_source_free(target, false, error), error));
            CHECK(near(pixel(target, 0, 0), first));
            CHECK(near(pixel(target, 3, 3), first));
            CHECK(checked(instance.render_source_free(target, true, error), error));
            const Pixel second{128, 191, 128, 255};
            CHECK(near(pixel(target, 0, 0), second));
            CHECK(near(pixel(target, 3, 3), second));

            instance.advance({.tick = 3, .elapsed = 0.9F, .delta = 0.15F});
            const auto beforeFailure = instance.statistics().draws;
            driver_probe::draws_until_failure = 3;
            CHECK(!instance.render_source_free(target, true, error));
            CHECK(instance.statistics().draws == beforeFailure + 2);
            CHECK(near(pixel(target, 0, 0), {0, 0, 0, 0}));
            // A persistent texture already changed. No replay can use the
            // failed candidate or reinterpret it as the old committed frame.
            CHECK(!instance.render_source_free(target, false, error));
        }

        auto declared_source = package;
        declared_source.passes.back().inputs.push_back({"unused", {ResourceKind::Source}});
        Program source_program;
        Instance source_instance;
        if (checked(
                source_program.initialize(std::move(declared_source), {}, error, eglGetProcAddress),
                error) &&
            checked(source_instance.initialize(source_program, 4, 4, error), error)) {
            CHECK(!source_instance.render_source_free(target, true, error));
        }
        auto implicit_source = package;
        implicit_source.passes.back().fragment += R"(
vec4 unused_source() { return hypr_sample_source(vec2(0.5)); }
)";
        Program implicit_program;
        Instance implicit_instance;
        if (checked(implicit_program.initialize(
                        std::move(implicit_source), {}, error, eglGetProcAddress),
                error) &&
            checked(implicit_instance.initialize(implicit_program, 4, 4, error), error)) {
            CHECK(!implicit_instance.render_source_free(target, true, error));
        }
        auto named_source = simple(R"(
uniform lowp sampler2D window_source;
layout(location=0) out vec4 color;
void main() { color = hypr_sample_source(window_source, hypr_window_uv()); }
)");
        named_source.passes[0].inputs.push_back({"window_source", {ResourceKind::Source}});
        Program named_program;
        Instance named_instance;
        const Pixel sourcePixel{40, 80, 120, 255};
        const auto sourceTexture = texture(1, 1, &sourcePixel);
        const Source source{sourceTexture, 1, 1};
        if (checked(named_program.initialize(std::move(named_source), {}, error, eglGetProcAddress),
                error) &&
            checked(named_instance.initialize(named_program, 4, 4, error), error) &&
            checked(named_instance.render(source, target, true, error), error)) {
            CHECK(near(pixel(target, 0, 0), sourcePixel));
            const auto beforeRejection = named_instance.statistics().draws;
            CHECK(!named_instance.render_source_free(target, true, error));
            CHECK(error ==
                  "source-free rendering requires an eligible package and private color target");
            CHECK(named_instance.statistics().draws == beforeRejection);
            CHECK(near(pixel(target, 0, 0), sourcePixel));
            CHECK(near(pixel(target, 3, 3), sourcePixel));
        }
        glDeleteTextures(1, &sourceTexture);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &output_texture);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void mrt_dimensions_are_checked_after_capture_size_resolution() {
        const Layers layers(4, 4);
        auto package = diffusion();
        package.textures[1].size = {4, 4};  // The other attachment scales with capture.
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 4, 4, error), error) ||
            !checked(instance.render(layers.source, layers.target, true, error), error)) {
            return;
        }
        const auto priorTextures = driver_probe::texture_calls;
        const auto priorBuffers = driver_probe::buffer_calls;
        CHECK(!instance.initialize(program, 2, 2, error));
        CHECK(driver_probe::texture_calls == priorTextures);
        CHECK(driver_probe::buffer_calls == priorBuffers);
        CHECK(error.find("incompatible GLES output dimensions") != std::string::npos);
        CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 3, 3), {16, 76, 0, 255}));
    }

    void render_only_failure_preserves_committed_and_pending_simulation() {
        const Layers layers(4, 4);
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(diffusion(), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 4, 4, error), error)) {
            return;
        }
        instance.advance({.tick = 1, .delta = 40.F / 255});
        CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
        instance.advance({.tick = 2, .delta = 20.F / 255});
        driver_probe::fail_draw = true;
        CHECK(!instance.render(layers.source, layers.target, false, error));
        CHECK(error.find("executing native shader pass") != std::string::npos);
        CHECK(!std::exchange(driver_probe::fail_draw, false));
        CHECK(instance.statistics().update_passes == 2);
        CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 3, 3), {59, 76, 40, 255}));
        CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
        CHECK(instance.statistics().update_passes == 4);
        CHECK(near(pixel(layers.target, 3, 3), {82, 76, 20, 255}));
        CHECK(glGetError() == GL_NO_ERROR);
    }

    std::vector<std::uint8_t> bytes(std::initializer_list<float> floats) {
        std::vector<std::uint8_t> bytes(floats.size() * sizeof(float));
        std::memcpy(bytes.data(), floats.begin(), bytes.size());
        return bytes;
    }

    Package particles() {
        Package package;
        package.textures = {{.name = "palette",
            .image_width = 1,
            .image_height = 2,
            .image = {255, 0, 0, 255, 0, 255, 0, 255}}};
        package.buffers = {
            {.name = "particles",
                .bytes = 32,
                .ping_pong = true,
                .initial = bytes({0.25, 0.25, 0, 0, 0.75, 0.75, 0, 0})},
            {.name = "physics", .bytes = 16, .initial = bytes({0.125F})},
            {.name = "corners",
                .bytes = 32,
                .initial =
                    bytes({-0.125F, -0.125F, 0.125F, -0.125F, 0.125F, 0.125F, -0.125F, 0.125F})},
        };
        package.meshes = {
            {.name = "state",
                .primitive = Primitive::Points,
                .count = 2,
                .attributes =
                    {{.location = 1, .components = 4, .stride = 16, .buffer = PARTICLE_READ}}},
            {.name = "quads",
                .count = 4,
                .instances = 2,
                .attributes = {{.location = 0,
                                   .components = 2,
                                   .stride = 8,
                                   .buffer = {ResourceKind::Buffer, 2}},
                    {.location = 1,
                        .components = 4,
                        .stride = 16,
                        .divisor = 1,
                        .buffer = PARTICLE_READ}},
                .indices = {0, 1, 2, 0, 2, 3}},
        };
        Pass step;
        step.name = "integrate";
        step.phase = Phase::Update;
        step.mesh = 0;
        step.transform_feedback = true;
        step.feedback = PARTICLE_WRITE;
        step.varyings = {"nextPosition"};
        step.blocks = {{"Physics", {ResourceKind::Buffer, 1}}};
        step.vertex = R"(
layout(std140) uniform Physics { vec4 shift; };
layout(location=1) in vec4 previousPosition;
out vec4 nextPosition;
void main() {
    nextPosition = previousPosition + shift;
    gl_Position = vec4(0,0,0,1);
    gl_PointSize = 1.0;
}
)";
        auto draw = raster("quads", R"(
flat in vec4 marker;
layout(location=0) out vec4 color;
void main() { color = marker; }
)");
        draw.mesh = 1;
        draw.inputs = {{"art", {ResourceKind::Texture, 0}}};
        draw.vertex = R"(
uniform highp sampler2D art;
layout(location=0) in vec2 corner;
layout(location=1) in vec4 position;
out vec2 hypr_uv;
flat out vec4 marker;
void main() {
    marker = texelFetch(art, ivec2(0,gl_InstanceID),0);
    vec2 targetUV = position.xy + corner + vec2(0, marker.r * 0.125);
    hypr_uv = targetUV;
    gl_Position = vec4(targetUV * 2.0 - 1.0,0,1);
}
)";
        package.passes = {std::move(step), std::move(draw)};
        return package;
    }

    void transient_feedback_requires_exact_complete_capture() {
        auto package = particles();
        package.buffers.push_back(
            {.name = "scratchBuffer", .bytes = 32, .lifetime = Lifetime::Transient});
        package.meshes.push_back({.name = "onePoint", .primitive = Primitive::Points, .count = 1});
        constexpr Ref scratch{ResourceKind::Buffer, 3};
        Pass init;
        init.name = "seedScratch";
        init.phase = Phase::Initialize;
        init.mesh = 0;
        init.transform_feedback = true;
        init.feedback = scratch;
        init.varyings = {"written"};
        init.vertex = R"(
out vec4 written;
void main() { written=vec4(1); gl_PointSize=1.0; gl_Position=vec4(0,0,0,1); }
)";
        auto update = init;
        update.name = "overwriteScratch";
        update.phase = Phase::Update;
        update.mesh = 2;  // Only the first vec4; the second would retain initialize-phase data.
        package.textures.push_back({.name = "observedTail", .lifetime = Lifetime::Transient});
        auto consume = raster("readTail",
            R"(
layout(std140) uniform Scratch { vec4 values[2]; };
layout(location=0) out vec4 color;
void main() { color = values[1]; }
)",
            {{ResourceKind::Texture, 1}});
        consume.phase = Phase::Update;
        consume.blocks = {{"Scratch", scratch}};
        package.passes.insert(package.passes.begin(), {init, update, consume});
        Program program;
        std::string error;
        CHECK(!program.initialize(package, {}, error, eglGetProcAddress));
        CHECK(error.find("every byte") != std::string::npos);

        // The nominal byte count fits exactly, but GLES would drop the third line vertex.
        package.meshes[0] = {.name = "incompleteLine", .primitive = Primitive::Lines, .count = 3};
        package.buffers[scratch.index].bytes = 48;
        CHECK(!program.initialize(std::move(package), {}, error, eglGetProcAddress));
        CHECK(error.find("complete primitives") != std::string::npos);
    }

    void feedback_storage_is_rebound_sequentially_for_uniform_and_vertex_inputs() {
        const Layers layers(4, 4);
        constexpr Ref data{ResourceKind::Buffer, 0};
        constexpr Ref scratch{ResourceKind::Texture, 0};
        Package package;
        package.buffers = {{.name = "storage", .bytes = 3 * 4 * sizeof(float)}};
        package.textures = {{.name = "scratch", .lifetime = Lifetime::Transient}};
        package.meshes = {
            {.name = "write", .primitive = Primitive::Points, .count = 3},
            {.name = "read",
                .attributes = {{.location = 0, .components = 4, .stride = 16, .buffer = data}}},
        };
        auto before = raster("bindBeforeFeedback",
            R"(
layout(std140) uniform Data { vec4 value; };
layout(location=0) out vec4 color;
void main() { color = value; }
)",
            {scratch});
        before.phase = Phase::Update;
        before.blocks = {{"Data", data}};
        Pass feedback;
        feedback.name = "writeValues";
        feedback.phase = Phase::Update;
        feedback.mesh = 0;
        feedback.transform_feedback = true;
        feedback.feedback = data;
        feedback.varyings = {"written"};
        feedback.vertex = R"(
out vec4 written;
void main() { written=vec4(0.25,0.75,0,1); gl_PointSize=1.0; gl_Position=vec4(0,0,0,1); }
)";
        auto after = raster("readAfterFeedback", R"(
layout(std140) uniform Data { vec4 value; };
in float vertexRed;
layout(location=0) out vec4 color;
void main() { color = vec4(vertexRed, value.g, 0, 1); }
)");
        after.mesh = 1;
        after.blocks = {{"Data", data}};
        after.vertex = R"(
layout(location=0) in vec4 state;
out float vertexRed;
out vec2 hypr_uv;
void main() {
    hypr_uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vertexRed = state.r;
    gl_Position = vec4(hypr_uv * 2.0 - 1.0, 0, 1);
}
)";
        package.passes = {std::move(before), std::move(feedback), std::move(after)};
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 4, 4, error), error)) {
            return;
        }
        instance.advance({.tick = 1});
        const auto prior = driver_probe::binding_violations;
        driver_probe::observe_feedback = true;
        const bool rendered = instance.render(layers.source, layers.target, true, error);
        driver_probe::observe_feedback = false;
        CHECK(driver_probe::binding_violations == prior);
        if (checked(rendered, error)) {
            CHECK(near(pixel(layers.target, 3, 3), {64, 191, 0, 255}));
        }
    }

    struct HostState {
        static constexpr std::array<GLenum, 32> INTEGERS{GL_CURRENT_PROGRAM,
            GL_VERTEX_ARRAY_BINDING,
            GL_ARRAY_BUFFER_BINDING,
            GL_ELEMENT_ARRAY_BUFFER_BINDING,
            GL_ACTIVE_TEXTURE,
            GL_DRAW_FRAMEBUFFER_BINDING,
            GL_READ_FRAMEBUFFER_BINDING,
            GL_DRAW_BUFFER0,
            GL_DRAW_BUFFER1,
            GL_READ_BUFFER,
            GL_BLEND_SRC_RGB,
            GL_BLEND_DST_RGB,
            GL_BLEND_SRC_ALPHA,
            GL_BLEND_DST_ALPHA,
            GL_BLEND_EQUATION_RGB,
            GL_BLEND_EQUATION_ALPHA,
            GL_PIXEL_PACK_BUFFER_BINDING,
            GL_PIXEL_UNPACK_BUFFER_BINDING,
            GL_PACK_ALIGNMENT,
            GL_PACK_ROW_LENGTH,
            GL_PACK_SKIP_ROWS,
            GL_PACK_SKIP_PIXELS,
            GL_UNPACK_ALIGNMENT,
            GL_UNPACK_ROW_LENGTH,
            GL_UNPACK_IMAGE_HEIGHT,
            GL_UNPACK_SKIP_ROWS,
            GL_UNPACK_SKIP_PIXELS,
            GL_UNPACK_SKIP_IMAGES,
            GL_UNIFORM_BUFFER_BINDING,
            GL_TRANSFORM_FEEDBACK_BINDING,
            GL_TRANSFORM_FEEDBACK_BUFFER_BINDING,
            GL_TRANSFORM_FEEDBACK_PAUSED};
        static constexpr std::array<GLenum, 11> CAPS{GL_BLEND,
            GL_SCISSOR_TEST,
            GL_STENCIL_TEST,
            GL_DEPTH_TEST,
            GL_CULL_FACE,
            GL_RASTERIZER_DISCARD,
            GL_SAMPLE_ALPHA_TO_COVERAGE,
            GL_SAMPLE_COVERAGE,
            GL_POLYGON_OFFSET_FILL,
            GL_PRIMITIVE_RESTART_FIXED_INDEX,
            GL_DITHER};
        std::array<GLint, INTEGERS.size()> ints{};
        std::array<GLboolean, CAPS.size()> caps{};
        std::array<GLint, 2> textures{}, samplers{}, indexed{};
        std::array<GLint64, 4> ranges{};
        std::array<GLint, 4> viewport{}, scissor{};
        std::array<GLfloat, 4> clear{};
        std::array<GLfloat, 2> depth_range{};
        std::array<GLboolean, 4> color_mask{};

        HostState() {
            for (std::size_t i = 0; i < INTEGERS.size(); ++i) ints[i] = integer(INTEGERS[i]);
            for (std::size_t i = 0; i < CAPS.size(); ++i) caps[i] = glIsEnabled(CAPS[i]);
            const auto active = integer(GL_ACTIVE_TEXTURE);
            for (unsigned i = 0; i < 2; ++i) {
                glActiveTexture(GL_TEXTURE0 + i);
                textures[i] = integer(GL_TEXTURE_BINDING_2D);
                samplers[i] = integer(GL_SAMPLER_BINDING);
            }
            glActiveTexture(active);
            glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &indexed[0]);
            glGetIntegeri_v(GL_TRANSFORM_FEEDBACK_BUFFER_BINDING, 0, &indexed[1]);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_START, 0, &ranges[0]);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, 0, &ranges[1]);
            glGetInteger64i_v(GL_TRANSFORM_FEEDBACK_BUFFER_START, 0, &ranges[2]);
            glGetInteger64i_v(GL_TRANSFORM_FEEDBACK_BUFFER_SIZE, 0, &ranges[3]);
            glGetIntegerv(GL_VIEWPORT, viewport.data());
            glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
            glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
            glGetFloatv(GL_DEPTH_RANGE, depth_range.data());
            glGetBooleanv(GL_COLOR_WRITEMASK, color_mask.data());
        }

        bool operator==(const HostState &) const = default;
    };

    GLuint host_feedback_program() {
        const auto vertex = gl_harness::detail::compile(GL_VERTEX_SHADER, R"(#version 300 es
out vec4 sent;
void main() { sent=vec4(0); gl_Position=vec4(0,0,0,1); gl_PointSize=1.0; }
)");
        const auto fragment =
            gl_harness::detail::compile(GL_FRAGMENT_SHADER, "#version 300 es\nvoid main() {}\n");
        const auto program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        const GLchar *varying = "sent";
        glTransformFeedbackVaryings(program, 1, &varying, GL_INTERLEAVED_ATTRIBS);
        glLinkProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint status = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &status);
        CHECK(status == GL_TRUE);
        return program;
    }

    void feedback_instancing_uniform_blocks_and_host_state() {
        const Layers layers(8, 8);
        const Layers other(8, 8);
        std::string error;
        Program program;
        Instance instance;
        const auto host = host_feedback_program();
        glUseProgram(host);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, other.target.framebuffer);
        const auto uboAlignment = integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT);
        std::array<GLuint, 5> buffers{};
        glGenBuffers(static_cast<GLsizei>(buffers.size()), buffers.data());
        for (const auto name : buffers) {
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glBufferData(GL_ARRAY_BUFFER, uboAlignment + 128, nullptr, GL_STATIC_DRAW);
        }
        GLuint vao = 0, tf = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[4]);
        glGenTransformFeedbacks(1, &tf);
        glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, tf);
        glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffers[0], 4, 32);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffers[1]);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], uboAlignment, 32);
        glBindBuffer(GL_UNIFORM_BUFFER, buffers[3]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffers[4]);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buffers[3]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
        glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 9);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 2);
        glPixelStorei(GL_UNPACK_SKIP_IMAGES, 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 8);
        glPixelStorei(GL_PACK_ROW_LENGTH, 6);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 1);
        glPixelStorei(GL_PACK_SKIP_ROWS, 2);
        GLuint sampler = 0;
        glGenSamplers(1, &sampler);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, other.source.texture);
        glBindSampler(0, sampler);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, other.target.texture);
        glBindSampler(1, sampler);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, layers.source.texture);
        glViewport(2, 3, 4, 5);
        glScissor(1, 2, 3, 4);
        glDepthRangef(0.25F, 0.75F);
        glClearColor(0.125F, 0.25F, 0.5F, 1);
        glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA);
        glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT);
        for (const auto cap : HostState::CAPS) glEnable(cap);
        CHECK(glGetError() == GL_NO_ERROR);
        const HostState before;
        const bool prepared =
            checked(program.initialize(particles(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 8, 8, error), error);
        CHECK(HostState{} == before);
        CHECK(glGetError() == GL_NO_ERROR);
        if (prepared) {
            CHECK(program.statistics().allocated_bytes == 32);  // PNG and shared EBO.
            CHECK(instance.statistics().allocated_bytes == 112);
            CHECK(instance.statistics().upload_bytes == 112);  // Includes UBO zero tail.
            instance.advance({.tick = 1});
            glBeginTransformFeedback(GL_POINTS);
            CHECK(integer(GL_TRANSFORM_FEEDBACK_ACTIVE) == GL_TRUE);
            CHECK(!instance.render(layers.source, layers.target, true, error));
            CHECK(error.find("unpaused") != std::string::npos);
            CHECK(instance.statistics().update_passes == 0);
            CHECK(integer(GL_TRANSFORM_FEEDBACK_ACTIVE) == GL_TRUE);
            glPauseTransformFeedback();
            const HostState paused;
            const auto prior = driver_probe::binding_violations;
            driver_probe::observe_feedback = true;
            const bool rendered =
                checked(instance.render(layers.source, layers.target, true, error), error);
            driver_probe::observe_feedback = false;
            CHECK(driver_probe::binding_violations == prior);
            CHECK(HostState{} == paused);
            CHECK(integer(GL_TRANSFORM_FEEDBACK_ACTIVE) == GL_TRUE);
            CHECK(integer(GL_TRANSFORM_FEEDBACK_PAUSED) == GL_TRUE);
            glResumeTransformFeedback();
            glEndTransformFeedback();
            CHECK(HostState{} == before);
            CHECK(glGetError() == GL_NO_ERROR);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0);
            if (rendered) {
                CHECK(near(pixel(layers.target, 3, 3), {255, 0, 0, 255}));
                CHECK(near(pixel(layers.target, 7, 6), {0, 255, 0, 255}));
                CHECK(near(
                    pixel(layers.target, 3, 1), {}));  // Vertex sampling deformed the first quad.
                CHECK(near(
                    pixel(layers.target, 1, 3), {}));  // UBO shifted the TF-produced positions.
                CHECK(instance.statistics().update_passes == 1);
                CHECK(instance.statistics().copy_bytes == 0);
            }
        }
        for (const auto cap : HostState::CAPS) glDisable(cap);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glUseProgram(0);
        glDeleteProgram(host);
        glDeleteTransformFeedbacks(1, &tf);
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(static_cast<GLsizei>(buffers.size()), buffers.data());
        glDeleteSamplers(1, &sampler);
        for (const auto property : {GL_UNPACK_ROW_LENGTH,
                 GL_UNPACK_IMAGE_HEIGHT,
                 GL_UNPACK_SKIP_PIXELS,
                 GL_UNPACK_SKIP_ROWS,
                 GL_UNPACK_SKIP_IMAGES,
                 GL_PACK_ROW_LENGTH,
                 GL_PACK_SKIP_ROWS,
                 GL_PACK_SKIP_PIXELS}) {
            glPixelStorei(property, 0);
        }
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glActiveTexture(GL_TEXTURE0);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void failed_preparation_preserves_generation_and_checks_gpu_limits() {
        const Layers layers(2, 2);
        Program program;
        Instance old_instance, fresh;
        std::string error;
        if (!checked(program.initialize(simple(), {}, error, eglGetProcAddress), error) ||
            !checked(old_instance.initialize(program, 2, 2, error), error)) {
            return;
        }
        auto broken = simple("void main() { tokenThatWillNeverCompile; }");
        CHECK(!program.initialize(std::move(broken), {}, error, eglGetProcAddress));
        CHECK(error.find("fragment") != std::string::npos);
        auto short_feedback = particles();
        short_feedback.passes[0].feedback = {ResourceKind::Buffer, 1};
        short_feedback.passes[0].blocks.clear();
        short_feedback.passes[0].vertex = R"(
out vec4 nextPosition;
void main() { nextPosition=vec4(1); gl_Position=vec4(0,0,0,1); gl_PointSize=1.0; }
)";
        CHECK(!program.initialize(std::move(short_feedback), {}, error, eglGetProcAddress));
        CHECK(error.find("too small") != std::string::npos);
        auto short_block = particles();
        short_block.buffers[1].bytes = 8;
        CHECK(!program.initialize(std::move(short_block), {}, error, eglGetProcAddress));
        CHECK(error.find("uniform block exceeds") != std::string::npos);
        CHECK(checked(old_instance.render(layers.source, layers.target, true, error), error));
        CHECK(near(pixel(layers.target, 0, 0), {255, 255, 255, 255}));

        auto replacement = simple(R"(
layout(location=0) out vec4 color;
void main() { color = vec4(intensity,0,0,1); }
)");
        replacement.parameters.push_back(
            {"intensity", {.type = ValueType::Float, .numbers = {1}}, 0, 1});
        Values outside{{.type = ValueType::Float, .numbers = {2}}};
        CHECK(!program.initialize(replacement, outside, error, eglGetProcAddress));
        outside.front().numbers[0] = std::numeric_limits<float>::quiet_NaN();
        CHECK(!program.initialize(replacement, outside, error, eglGetProcAddress));
        const auto values = parameter_values(replacement, R"({"intensity":0.25})");
        CHECK(values.has_value());
        if (!values ||
            !checked(program.initialize(replacement, *values, error, eglGetProcAddress), error)) {
            return;
        }
        replacement.passes.clear();  // A mutable caller cannot change the frozen generation.
        if (!checked(fresh.initialize(program, 2, 2, error), error)) {
            return;
        }
        program.release();  // Both instances must retain their own compiled generation.
        CHECK(checked(fresh.render(layers.source, layers.target, true, error), error));
        CHECK(near(pixel(layers.target, 0, 0), {64, 0, 0, 255}));
        CHECK(checked(old_instance.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 0, 0), {255, 255, 255, 255}));

        auto oversized = simple();
        oversized.textures.push_back(
            {.name = "large", .format = Format::RGBA32F, .ping_pong = true});
        CHECK(
            checked(program.initialize(std::move(oversized), {}, error, eglGetProcAddress), error));
        const auto storageCalls = driver_probe::texture_calls;
        const auto bufferCalls = driver_probe::buffer_calls;
        CHECK(!fresh.initialize(program, 4096, 4096, error));
        CHECK(driver_probe::texture_calls == storageCalls);
        CHECK(driver_probe::buffer_calls == bufferCalls);
        CHECK(
            error.find("budget") != std::string::npos || error.find("extent") != std::string::npos);
        CHECK(checked(fresh.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 0, 0), {64, 0, 0, 255}));

        const auto limit =
            std::min(integer(GL_MAX_DRAW_BUFFERS), integer(GL_MAX_COLOR_ATTACHMENTS));
        if (limit < static_cast<GLint>(MAX_TEXTURES)) {
            auto oversized_mrt = simple();
            auto mrt =
                raster("mrt", R"(layout(location=0) out vec4 c; void main(){ c=vec4(1); })", {});
            for (GLint i = 0; i <= limit; ++i) {
                oversized_mrt.textures.push_back(
                    {.name = "mrt" + std::to_string(i), .lifetime = Lifetime::Transient});
                mrt.outputs.push_back({ResourceKind::Texture, static_cast<std::uint16_t>(i)});
            }
            oversized_mrt.passes.insert(oversized_mrt.passes.begin(), std::move(mrt));
            CHECK(!program.initialize(std::move(oversized_mrt), {}, error, eglGetProcAddress));
            CHECK(error.find("MRT exceeds") != std::string::npos);
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void float_outputs_follow_actual_framebuffer_support() {
        constexpr std::array formats{std::pair{Format::RGBA16F, GLenum{GL_RGBA16F}},
            std::pair{Format::RGBA32F, GLenum{GL_RGBA32F}}};
        const Layers layers(2, 2);
        for (const auto &[format, glFormat] : formats) {
            const auto testTexture = texture(2, 2, nullptr, glFormat);
            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, testTexture, 0);
            const bool supported =
                glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &testTexture);
            auto package = simple(R"(
uniform highp sampler2D scratchField;
layout(location=0) out vec4 c;
void main(){ c=vec4(texture(scratchField,hypr_uv).rgb * 0.25,1); }
)");
            package.textures.push_back(
                {.name = "scratch", .format = format, .lifetime = Lifetime::Transient});
            const Ref scratch{ResourceKind::Texture, 0};
            package.passes[0].inputs = {{"scratchField", scratch}};
            package.passes.insert(package.passes.begin(),
                raster("float_out",
                    R"(
layout(location=0) out vec4 c;
void main(){ c=vec4(2,3,1,1); }
)",
                    {scratch}));
            Program program;
            Instance instance;
            std::string error;
            const bool prepared =
                program.initialize(std::move(package), {}, error, eglGetProcAddress);
            CHECK(prepared == supported);
            if (!prepared) {
                CHECK(error.find("unsupported GLES framebuffer") != std::string::npos);
                continue;
            }
            const bool initialized = instance.initialize(program, 2, 2, error);
            CHECK(initialized == supported);
            if (initialized &&
                checked(instance.render(layers.source, layers.target, true, error), error)) {
                CHECK(near(pixel(layers.target, 1, 1), {128, 191, 64, 255}));
            }
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void unsupported_combinations_stop_before_full_storage_and_asset_upload() {
        Program program;
        std::string error;
        const auto calls = driver_probe::texture_calls;
        const auto large = driver_probe::large_textures;
        const auto buffers = driver_probe::buffer_calls;
        driver_probe::fail_format_probe = true;
        CHECK(!program.initialize(diffusion(), {}, error, eglGetProcAddress));
        CHECK(!std::exchange(driver_probe::fail_format_probe, false));
        CHECK(error.find("unsupported GLES framebuffer") != std::string::npos);
        CHECK(driver_probe::texture_calls == calls + 1);  // One actual 1x1 probe, no asset upload.
        CHECK(driver_probe::large_textures == large);
        CHECK(driver_probe::buffer_calls == buffers);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void raster_outputs_must_match_the_manifest_locations_and_types() {
        constexpr std::array bad{
            R"(
layout(location=0) out vec4 a;
void main() { a = vec4(1); }
)",
            R"(
layout(location=0) out vec4 a;
layout(location=1) out ivec4 b;
void main() { a = vec4(1); b = ivec4(2); }
)",
            R"(
layout(location=0) out vec4 a;
#if 1
layout(location=1) out vec4 b;
#endif
void main() { a = vec4(1); b = vec4(2); }
)",
            R"(
layout(location=0) out vec4 a;
#define DECLARE(name) layout(location=1) out vec4 name
DECLARE(b);
void main() { a = vec4(1); b = vec4(2); }
)",
            R"(
layout(location=0) out vec4 a;
#define b otherName
layout(location=1) out vec4 b;
void main() { a = vec4(1); b = vec4(2); }
)",
        };
        Program program;
        std::string error;
        const auto calls = driver_probe::texture_calls;
        for (const auto *fragment : bad) {
            auto fixture = diffusion();
            fixture.passes[2].fragment = fragment;
            CHECK(!program.initialize(std::move(fixture), {}, error, eglGetProcAddress));
            CHECK(error.find("fragment") != std::string::npos);
        }
        CHECK(driver_probe::texture_calls == calls);

        auto allowed = simple(R"(
#define TINT(x) (vec4((x), 0, 0, 1))
layout(location=0) out highp vec4 color;
void shade(out vec4 result) { result = TINT(0.125); }
void main() { shade(color); }
)");
        const Layers layers(2, 2);
        Instance instance;
        if (checked(program.initialize(std::move(allowed), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 2, 2, error), error) &&
            checked(instance.render(layers.source, layers.target, true, error), error)) {
            CHECK(near(pixel(layers.target, 1, 1), {32, 0, 0, 255}));
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    // H-04: tearing down one instance while no GLES context is bound here proves
    // nothing about the shared owner's context; the sibling Program and its owned
    // objects must survive intact.
    void compute_instance_teardown_preserves_sibling_on_unavailable_context() {
        const auto source =
            std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
        const auto fixture = source / "sdk/examples/shaders/compute-stencil/effect.json";
        auto loaded = load_package(fixture.string());
        CHECK(loaded.has_value());
        if (!loaded) return;
        const Layers layers(8, 8);
        const EGLDisplay display = eglGetCurrentDisplay();
        EGLContext context = eglGetCurrentContext();
        const EGLSurface drawSurface = eglGetCurrentSurface(EGL_DRAW);
        const EGLSurface readSurface = eglGetCurrentSurface(EGL_READ);
        const hyprimate::compute::GlResolver computeResolver = compute_test::egl_resolver(context);
        Program program;
        Instance first, second;
        std::string error;
        auto values = parameter_values(*loaded);
        CHECK(values.has_value());
        if (!values) return;
        if (!checked(program.initialize(
                         std::move(*loaded), *values, error, eglGetProcAddress, computeResolver),
                error) ||
            !checked(first.initialize(program, 8, 8, error), error) ||
            !checked(second.initialize(program, 8, 8, error), error))
            return;
        CHECK(checked(first.render(layers.source, layers.target, true, error), error));
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
        // No GLES context is current on this thread: instance teardown proves
        // nothing about the owner context and must not retire shared resources.
        first.abandon();
        CHECK(!first.render(layers.source, layers.target, false, error));
        CHECK(eglMakeCurrent(display, drawSurface, readSurface, context) == EGL_TRUE);
        // The shared Program stays armed; the sibling still renders its owned objects.
        CHECK(checked(second.render(layers.source, layers.target, true, error), error));
        CHECK(second.compute_statistics().native_dispatches +
                  second.compute_statistics().slibs_dispatches >
              0);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void owner_proof_controls_program_and_instance_deletion() {
        const auto display = eglGetCurrentDisplay();
        const auto context = eglGetCurrentContext();
        const auto drawSurface = eglGetCurrentSurface(EGL_DRAW);
        const auto readSurface = eglGetCurrentSurface(EGL_READ);
        enum class Cleanup { Owner, Unbound, Vetoed, Revoked };
        for (const auto cleanup :
            {Cleanup::Owner, Cleanup::Unbound, Cleanup::Vetoed, Cleanup::Revoked}) {
            auto resolver_context = context;
            hyprimate::compute::GlResolver resolver{};
            if (cleanup == Cleanup::Vetoed) {
                resolver = compute_test::egl_resolver(resolver_context);
            }
            Program program;
            Instance instance;
            std::string error;
            if (!checked(
                    program.initialize(simple(), {}, error, eglGetProcAddress, resolver), error) ||
                !checked(instance.initialize(program, 8, 8, error), error))
                return;
            if (cleanup == Cleanup::Unbound &&
                !checked(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) ==
                             EGL_TRUE,
                    "unbind the owner context"))
                return;
            if (cleanup == Cleanup::Vetoed) resolver_context = EGL_NO_CONTEXT;
            const auto programs = driver_probe::program_deletes;
            const auto vaos = driver_probe::vao_deletes;
            if (cleanup == Cleanup::Revoked)
                program.abandon();
            else
                program.release();
            instance.release();  // This also drops the last reference to the prepared program.
            const unsigned expected = cleanup == Cleanup::Owner ? 1 : 0;
            CHECK(driver_probe::program_deletes - programs == expected);
            CHECK(driver_probe::vao_deletes - vaos == expected);
            if (cleanup == Cleanup::Unbound &&
                !checked(eglMakeCurrent(display, drawSurface, readSurface, context) == EGL_TRUE,
                    "restore the owner context"))
                return;
        }
    }

    void compute_instances_keep_authorized_state_and_generation() {
        const auto source =
            std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
        const auto fixture = source / "sdk/examples/shaders/compute-stencil/effect.json";
        auto loaded = load_package(fixture.string());
        CHECK(loaded.has_value());
        if (!loaded) return;
        const Layers layers(8, 8);
        EGLContext context = eglGetCurrentContext();
        const hyprimate::compute::GlResolver computeResolver = compute_test::egl_resolver(context);
        Program program;
        Instance first, second;
        std::string error;
        auto values = parameter_values(*loaded);
        CHECK(values.has_value());
        if (!values) return;
        auto fixture_package = std::move(*loaded);
        auto replacement = fixture_package;
        if (!checked(
                program.initialize(
                    std::move(fixture_package), *values, error, eglGetProcAddress, computeResolver),
                error) ||
            !checked(first.initialize(program, 8, 8, error), error) ||
            !checked(second.initialize(program, 8, 8, error), error))
            return;
        constexpr std::size_t instanceBudget = 128ULL * 1024 * 1024;
        const auto priorTextureCalls = driver_probe::texture_calls;
        Instance ancillary_over_budget;
        CHECK(!ancillary_over_budget.initialize(program, 8, 8, error, instanceBudget));
        CHECK(error.find("128 MiB") != std::string::npos);
        CHECK(driver_probe::texture_calls == priorTextureCalls);
        CHECK(!first.initialize(
            program, 8, 8, error, instanceBudget - first.statistics().allocated_bytes + 1));

        CHECK(!first.render(layers.source, layers.target, false, error));
        CHECK(first.compute_statistics().native_dispatches == 0);
        CHECK(first.compute_statistics().slibs_dispatches == 0);
        CHECK(checked(first.render(layers.source, layers.target, true, error), error));
        const auto primed = first.compute_statistics();
        CHECK(primed.native_dispatches + primed.slibs_dispatches > 0);
        CHECK(checked(first.render(layers.source, layers.target, false, error), error));
        const auto replay = first.compute_statistics();
        CHECK(replay.native_dispatches == primed.native_dispatches);
        CHECK(replay.slibs_dispatches == primed.slibs_dispatches);
        CHECK(replay.samples > primed.samples);
        CHECK(checked(second.render(layers.source, layers.target, true, error), error));
        CHECK(second.compute_statistics().native_dispatches +
                  second.compute_statistics().slibs_dispatches ==
              primed.native_dispatches + primed.slibs_dispatches);
        first.advance({.tick = 1, .seed = 17, .delta = 0.1F});
        second.advance({.tick = 1, .seed = 23, .delta = 0.2F});
        CHECK(checked(first.render(layers.source, layers.target, true, error), error));
        const auto firstCommittedPixel = pixel(layers.target, 3, 3);
        CHECK(checked(second.render(layers.source, layers.target, true, error), error));
        const auto beforePendingReplay = first.compute_statistics();
        const auto committedPixel = firstCommittedPixel;
        first.advance({.tick = 2, .seed = 17, .delta = 0.75F});
        CHECK(checked(first.render(layers.source, layers.target, false, error), error));
        CHECK(pixel(layers.target, 3, 3) == committedPixel);
        CHECK(
            first.compute_statistics().native_dispatches == beforePendingReplay.native_dispatches);
        CHECK(first.compute_statistics().slibs_dispatches == beforePendingReplay.slibs_dispatches);
        CHECK(checked(first.render(layers.source, layers.target, true, error), error));
        const auto committed = first.compute_statistics();
        CHECK(committed.native_dispatches + committed.slibs_dispatches >
              beforePendingReplay.native_dispatches + beforePendingReplay.slibs_dispatches);
        const auto resizedPixel = pixel(layers.target, 3, 3);
        CHECK(checked(first.initialize(program, 10, 9, error), error));
        CHECK(checked(first.render(layers.source, layers.target, false, error), error));
        CHECK(pixel(layers.target, 3, 3) == resizedPixel);
        CHECK(first.compute_statistics().native_dispatches == committed.native_dispatches);
        CHECK(first.compute_statistics().slibs_dispatches == committed.slibs_dispatches);

        auto oversized = replacement;
        for (unsigned i = 0; i < 5; ++i) {
            oversized.fields.push_back({"extra" + std::to_string(i),
                {hyprimate::compute::Element::Float, 1},
                std::nullopt,
                1.0F,
                Lifetime::Persistent,
                true});
        }
        Program oversized_program;
        Instance rejected;
        CHECK(checked(oversized_program.initialize(
                          std::move(oversized), *values, error, eglGetProcAddress, computeResolver),
            error));
        CHECK(!rejected.initialize(oversized_program, 2048, 2048, error));
        CHECK(error.find("128 MiB") != std::string::npos);
        CHECK(checked(first.render(layers.source, layers.target, false, error), error));
        replacement.passes.back().fragment += "\nthis is not valid GLSL;\n";
        CHECK(!program.initialize(
            std::move(replacement), *values, error, eglGetProcAddress, computeResolver));
        CHECK(first.compute_statistics().native_dispatches == committed.native_dispatches);
        CHECK(first.compute_statistics().slibs_dispatches == committed.slibs_dispatches);
        first.abandon();
        CHECK(checked(second.render(layers.source, layers.target, false, error), error));

        // A private computation plus a constant draw does not sample the borrowed source.
        // A disabled attachment holding that source is not a field alias.
        auto constant = load_package(fixture.string());
        if (!checked(bool(constant), "load constant-render compute fixture")) return;
        constant->passes.back() = raster("constant", R"(
layout(location=0) out vec4 color;
void main() { color = vec4(0.25, 0.0, 0.0, 1.0); }
)");
        Program constant_program;
        Instance constant_instance;
        if (!checked(constant_program.initialize(
                         std::move(*constant), *values, error, eglGetProcAddress, computeResolver),
                error) ||
            !checked(constant_instance.initialize(constant_program, 8, 8, error), error))
            return;
        const auto priorDrawFbo = integer(GL_DRAW_FRAMEBUFFER_BINDING);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, layers.source.texture, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(priorDrawFbo));
        CHECK(checked(constant_instance.render(layers.source, layers.target, true, error), error));
        const auto statistics = constant_instance.compute_statistics();
        CHECK(statistics.native_dispatches + statistics.slibs_dispatches > 0);
        // GLES limits the framebuffer extent to the intersection of its attachments (source is
        // 1x1).
        CHECK(near(pixel(layers.target, 0, 0), {64, 0, 0, 255}));
        CHECK((pixel(layers.target, 0, 0, GL_COLOR_ATTACHMENT1) == Pixel{255, 255, 255, 255}));
        CHECK(glGetError() == GL_NO_ERROR);
    }
    void indexed_color_state_is_preserved_during_prepare_and_mrt_draws() {
        const char *suffix = integer(GL_MINOR_VERSION) >= 2 ? "" : nullptr;
        if (!suffix) {
            const auto extensions = integer(GL_NUM_EXTENSIONS);
            for (GLint i = 0; i < extensions; ++i) {
                const auto *extension =
                    reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i));
                const std::string_view name(extension ? extension : "");
                if (name == "GL_EXT_draw_buffers_indexed") {
                    suffix = "EXT";
                    break;
                }
                if (name == "GL_OES_draw_buffers_indexed") suffix = "OES";
            }
        }
        if (!suffix) {
            return;  // No indexed host state on this driver.
        }
        using Enable = void(GL_APIENTRYP)(GLenum, GLuint);
        using Enabled = GLboolean(GL_APIENTRYP)(GLenum, GLuint);
        using Mask = void(GL_APIENTRYP)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
        using Equation = void(GL_APIENTRYP)(GLuint, GLenum, GLenum);
        using Factors = void(GL_APIENTRYP)(GLuint, GLenum, GLenum, GLenum, GLenum);
        const auto name = [suffix](const char *stem) { return std::string(stem) + suffix; };
        const auto enableSlot = driver_probe::resolve<Enable>(name("glEnablei").c_str());
        const auto enabledSlot = driver_probe::resolve<Enabled>(name("glIsEnabledi").c_str());
        const auto maskSlot = driver_probe::resolve<Mask>(name("glColorMaski").c_str());
        const auto equation =
            driver_probe::resolve<Equation>(name("glBlendEquationSeparatei").c_str());
        const auto factors = driver_probe::resolve<Factors>(name("glBlendFuncSeparatei").c_str());

        const Layers layers(4, 4);
        const auto snapshot = [&] {
            std::array<std::array<GLint, 11>, 3> slots{};
            constexpr std::array<GLenum, 6> tokens{GL_BLEND_SRC_RGB,
                GL_BLEND_DST_RGB,
                GL_BLEND_SRC_ALPHA,
                GL_BLEND_DST_ALPHA,
                GL_BLEND_EQUATION_RGB,
                GL_BLEND_EQUATION_ALPHA};
            for (GLuint i = 0; i < slots.size(); ++i) {
                auto &slot = slots[i];
                glGetIntegeri_v(GL_COLOR_WRITEMASK, i, slot.data());
                slot[4] = enabledSlot(GL_BLEND, i);
                for (std::size_t j = 0; j < tokens.size(); ++j) {
                    glGetIntegeri_v(tokens[j], i, &slot[5 + j]);
                }
            }
            return slots;
        };
        glDisable(GL_BLEND);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ZERO);
        enableSlot(GL_BLEND, 1);
        maskSlot(1, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
        maskSlot(2, GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
        equation(1, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT);
        factors(1, GL_SRC_ALPHA, GL_ONE, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA);
        const auto before = snapshot();
        CHECK(before[0] != before[1]);
        CHECK(before[0] != before[2]);
        CHECK(glGetError() == GL_NO_ERROR);

        Program program;
        Instance instance;
        std::string error;
        CHECK(!program.initialize(diffusion(), {}, error));
        CHECK(error.find("procedure resolver") != std::string::npos);
        CHECK(snapshot() == before);
        const bool prepared =
            checked(program.initialize(diffusion(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error);
        CHECK(snapshot() == before);
        if (prepared) {
            CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
            CHECK(snapshot() == before);
            CHECK(near(pixel(layers.target, 3, 3), {16, 76, 0, 255}));
        }
        glDisable(GL_BLEND);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ZERO);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void private_depth_occludes_geometry_without_touching_caller_depth() {
        const auto manifest =
            std::filesystem::path{HYPRIMATE_SHADER_EXAMPLES} / "depth/effect.json";
        const auto loaded = load_package(manifest.string());
        if (!loaded) {
            (void)checked(false, loaded.error());
            return;
        }
        auto bad = *loaded;
        bad.version = 1;
        CHECK(!validate_package(bad));
        bad = *loaded;
        bad.passes.back().depth_test = DepthTest::Less;
        CHECK(validate_package(bad));

        constexpr unsigned width = 16, height = 16;
        const Layers layers{width, height};
        const GLint originalRenderbuffer = integer(GL_RENDERBUFFER_BINDING);
        const GLint originalDepthFunc = integer(GL_DEPTH_FUNC);
        const auto originalDepthMask = integer(GL_DEPTH_WRITEMASK);
        const bool originalDepthTest = glIsEnabled(GL_DEPTH_TEST);
        GLuint caller_depth = 0;
        glGenRenderbuffers(1, &caller_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        glFramebufferRenderbuffer(
            GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
        constexpr GLfloat callerNear = 0;
        glDepthMask(GL_TRUE);
        glClearBufferfv(GL_DEPTH, 0, &callerNear);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_GREATER);
        glDisable(GL_DEPTH_TEST);

        const auto untouched = [&](bool enabled) {
            GLint attached = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &attached);
            CHECK(attached == static_cast<GLint>(caller_depth));
            CHECK(integer(GL_RENDERBUFFER_BINDING) == static_cast<GLint>(caller_depth));
            CHECK(integer(GL_DEPTH_FUNC) == GL_GREATER);
            CHECK(integer(GL_DEPTH_WRITEMASK) == GL_FALSE);
            CHECK(bool(glIsEnabled(GL_DEPTH_TEST)) == enabled);
        };
        {
            Program program;
            Instance instance;
            std::string error;
            if (checked(program.initialize(*loaded, {}, error, eglGetProcAddress), error) &&
                checked(instance.initialize(program, width, height, error), error)) {
                untouched(false);
                // Exactly enough for the color intermediate, not for its depth scratch.
                CHECK(!instance.initialize(
                    program, width, height, error, MAX_INSTANCE_BYTES - width * height * 4));
                CHECK(error.find("storage budget") != std::string::npos);

                Frame frame{.tick = 1, .progress = 0.25F};
                instance.advance(frame);
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 8, 8), {242, 153, 140, 255}));
                untouched(false);

                const auto hasExtension = [](std::string_view name) {
                    const auto count = integer(GL_NUM_EXTENSIONS);
                    for (GLint i = 0; i < count; ++i) {
                        const auto *value = glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i));
                        if (value && name == reinterpret_cast<const char *>(value)) return true;
                    }
                    return false;
                };
                if (hasExtension("GL_EXT_clip_control")) {
                    using ClipControl = void(GL_APIENTRYP)(GLenum, GLenum);
                    auto clip_control = driver_probe::resolve<ClipControl>("glClipControlEXT");
                    constexpr GLenum origin = 0x935C, mode = 0x935D;
                    constexpr GLenum lowerLeft = 0x8CA1, negativeOneToOne = 0x935E,
                                     zeroToOne = 0x935F;
                    clip_control(lowerLeft, zeroToOne);
                    CHECK(!instance.initialize(program, width, height, error));
                    CHECK(!instance.render(layers.source, layers.target, false, error));
                    CHECK(error.find("clip_control") != std::string::npos);
                    CHECK(integer(origin) == lowerLeft && integer(mode) == zeroToOne);
                    CHECK(near(pixel(layers.target, 8, 8), {242, 153, 140, 255}));
                    clip_control(lowerLeft, negativeOneToOne);
                    std::fprintf(stderr, "Private depth: checked nondefault clip control\n");
                }
                if (hasExtension("GL_EXT_depth_clamp") || hasExtension("GL_NV_depth_clamp")) {
                    constexpr GLenum clamp = 0x864F;
                    glEnable(clamp);
                    CHECK(!instance.render(layers.source, layers.target, false, error));
                    CHECK(error.find("depth clamp") != std::string::npos);
                    CHECK(glIsEnabled(clamp));
                    CHECK(near(pixel(layers.target, 8, 8), {242, 153, 140, 255}));
                    glDisable(clamp);
                    std::fprintf(stderr, "Private depth: checked active depth clamp\n");
                }

                glEnable(GL_DEPTH_TEST);
                frame.tick = 2;
                frame.progress = 0.75F;
                instance.advance(frame);
                CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
                CHECK(near(pixel(layers.target, 8, 8), {242, 153, 140, 255}));
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 8, 8), {140, 179, 242, 255}));
                untouched(true);

                frame.tick = 3;
                frame.progress = 0.5F;
                instance.advance(frame);
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 8, 8), {230, 51, 26, 255}));

                driver_probe::fail_draw = true;
                CHECK(!instance.render(layers.source, layers.target, false, error));
                untouched(true);
                CHECK(near(pixel(layers.target, 8, 8), {230, 51, 26, 255}));

                auto equal = *loaded;
                equal.passes.front().depth_test = DepthTest::LessEqual;
                if (checked(program.initialize(std::move(equal), {}, error, eglGetProcAddress),
                        error) &&
                    checked(instance.initialize(program, width, height, error), error)) {
                    instance.advance(frame);
                    CHECK(
                        checked(instance.render(layers.source, layers.target, true, error), error));
                    CHECK(near(pixel(layers.target, 8, 8), {26, 102, 230, 255}));
                    untouched(true);
                }
            }
        }
        if (originalDepthTest)
            glEnable(GL_DEPTH_TEST);
        else
            glDisable(GL_DEPTH_TEST);
        glDepthFunc(static_cast<GLenum>(originalDepthFunc));
        glDepthMask(static_cast<GLboolean>(originalDepthMask));
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(originalRenderbuffer));
        glDeleteRenderbuffers(1, &caller_depth);
        CHECK(glGetError() == GL_NO_ERROR);
    }
    void shared_depth_layers_render_and_replay_without_borrowing_host_depth() {
        constexpr unsigned width = 64, height = 64;
        const auto manifest =
            std::filesystem::path{HYPRIMATE_SHADER_EXAMPLES} / "depth/layers.json";
        const auto loaded = load_package(manifest.string());
        if (!loaded) {
            (void)checked(false, loaded.error());
            return;
        }
        CHECK(loaded->version == 2);
        CHECK(loaded->passes.size() == 4);
        CHECK((loaded->passes[0].depth_attachment ==
               std::optional<DepthAttachmentOptions>{
                   DepthAttachmentOptions{"scene_depth", true, true}}));
        CHECK((loaded->passes[1].depth_attachment ==
               std::optional<DepthAttachmentOptions>{
                   DepthAttachmentOptions{"scene_depth", false, false}}));
        CHECK((loaded->passes[2].depth_attachment ==
               std::optional<DepthAttachmentOptions>{
                   DepthAttachmentOptions{"scene_depth", false, true}}));

        const auto originalReadFramebuffer = integer(GL_READ_FRAMEBUFFER_BINDING);
        const auto originalDrawFramebuffer = integer(GL_DRAW_FRAMEBUFFER_BINDING);
        const auto originalRenderbuffer = integer(GL_RENDERBUFFER_BINDING);
        const auto originalDepthFunction = integer(GL_DEPTH_FUNC);
        const auto originalDepthMask = integer(GL_DEPTH_WRITEMASK);
        const auto originalDepthTest = glIsEnabled(GL_DEPTH_TEST);
        auto mismatched = *loaded;
        Texture small;
        small.name = "small_scene";
        small.size = {16, 16};
        small.lifetime = Lifetime::Transient;
        mismatched.textures.push_back(std::move(small));
        auto mismatched_pass = mismatched.passes.front();
        mismatched_pass.name = "different_depth_extent";
        mismatched_pass.outputs[0] = {ResourceKind::Texture,
            static_cast<std::uint16_t>(mismatched.textures.size() - 1),
            Side::Single};
        mismatched.passes.insert(mismatched.passes.begin() + 1, std::move(mismatched_pass));
        Program mismatched_program;
        Instance mismatched_instance;
        std::string error;
        CHECK(checked(
            mismatched_program.initialize(std::move(mismatched), {}, error, eglGetProcAddress),
            error));
        CHECK(!mismatched_instance.initialize(mismatched_program, width, height, error));
        CHECK(!error.empty());
        Layers layers{width, height};
        GLuint caller_depth = 0;
        glGenRenderbuffers(1, &caller_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferRenderbuffer(
            GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
        const GLfloat callerValue = 0.23F;
        glDepthMask(GL_TRUE);
        glClearBufferfv(GL_DEPTH, 0, &callerValue);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glDisable(GL_DEPTH_TEST);
        CHECK(glGetError() == GL_NO_ERROR);

        const auto depthProbe = gl_harness::build_program(R"(#version 300 es
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
})",
            R"(#version 300 es
precision highp float;
layout(location=0) out vec4 color;
void main() {
    gl_FragDepth = gl_FragCoord.x < 32.0 ? 0.1 : 0.35;
    color = vec4(0.0, 1.0, 0.0, 1.0);
})");
        CHECK(depthProbe != 0);
        const auto callerDepthIsRetained = [&] {
            GLint attached = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &attached);
            CHECK(attached == static_cast<GLint>(caller_depth));
            CHECK(integer(GL_DEPTH_FUNC) == GL_GREATER);
            CHECK(integer(GL_DEPTH_WRITEMASK) == GL_FALSE);
            CHECK(!glIsEnabled(GL_DEPTH_TEST));
            if (depthProbe == 0) return;
            const auto currentProgram = integer(GL_CURRENT_PROGRAM);
            std::array<GLint, 4> viewport{};
            glGetIntegerv(GL_VIEWPORT, viewport.data());
            constexpr std::array black{0.F, 0.F, 0.F, 1.F};
            glClearBufferfv(GL_COLOR, 0, black.data());
            glUseProgram(depthProbe);
            glViewport(0, 0, width, height);
            glEnable(GL_DEPTH_TEST);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDisable(GL_DEPTH_TEST);
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            glUseProgram(static_cast<GLuint>(currentProgram));
            CHECK(near(pixel(layers.target, 16, 32), {0, 0, 0, 255}));
            CHECK(near(pixel(layers.target, 48, 32), {0, 255, 0, 255}));
        };

        Program program;
        Instance instance;
        if (checked(program.initialize(*loaded, {}, error, eglGetProcAddress), error)) {
            Instance under_budget;
            CHECK(!under_budget.initialize(
                program, width, height, error, MAX_INSTANCE_BYTES - width * height * 4));
            CHECK(error.find("storage budget") != std::string::npos);
            if (checked(instance.initialize(program, width, height, error), error)) {
                callerDepthIsRetained();
                instance.advance({.tick = 1});
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 23, 32), {14, 206, 92, 255}));
                CHECK(near(pixel(layers.target, 40, 32), {20, 110, 242, 255}));
                CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
                callerDepthIsRetained();
                CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
                CHECK(near(pixel(layers.target, 23, 32), {14, 206, 92, 255}));
                CHECK(near(pixel(layers.target, 40, 32), {20, 110, 242, 255}));
                CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
                callerDepthIsRetained();
            }
        }

        auto isolated = *loaded;
        isolated.passes[1].depth_attachment->name = "other_depth";
        isolated.passes[1].depth_attachment->clear = true;
        isolated.passes[1].depth_attachment->write = true;
        Program isolated_program;
        Instance isolated_instance;
        if (checked(isolated_program.initialize(std::move(isolated), {}, error, eglGetProcAddress),
                error) &&
            checked(isolated_instance.initialize(isolated_program, width, height, error), error)) {
            isolated_instance.advance({.tick = 1});
            CHECK(checked(
                isolated_instance.render(layers.source, layers.target, true, error), error));
            CHECK(near(pixel(layers.target, 40, 32), {14, 206, 92, 255}));
            CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
            callerDepthIsRetained();
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(originalReadFramebuffer));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(originalDrawFramebuffer));
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(originalRenderbuffer));
        glDepthFunc(static_cast<GLenum>(originalDepthFunction));
        glDepthMask(static_cast<GLboolean>(originalDepthMask));
        if (originalDepthTest)
            glEnable(GL_DEPTH_TEST);
        else
            glDisable(GL_DEPTH_TEST);
        glDeleteRenderbuffers(1, &caller_depth);
        glDeleteProgram(depthProbe);
        CHECK(glGetError() == GL_NO_ERROR);
    }
    Package output_depth_layers() {
        const auto manifest =
            std::filesystem::path{HYPRIMATE_SHADER_EXAMPLES} / "depth/layers.json";
        auto loaded = load_package(manifest.string());
        CHECK(loaded.has_value());
        if (!loaded) return {};
        loaded->passes.pop_back();
        for (auto &pass : loaded->passes) pass.outputs = {OUTPUT};
        return std::move(*loaded);
    }

    void private_output_depth_preserves_host_and_rejects_invalid_targets() {
        constexpr unsigned width = 64, height = 64;
        const auto package = output_depth_layers();
        Program program;
        Instance instance;
        std::string error;
        const bool ready =
            checked(program.initialize(package, {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, width, height, error), error);
        if (!ready) return;
        Layers layers{width, height};
        layers.target.clear_before_render = true;
        layers.target.private_output = PrivateOutput{width, height, width * height * 4};
        const auto originalDepthFunc = integer(GL_DEPTH_FUNC);
        const auto originalDepthMask = integer(GL_DEPTH_WRITEMASK);
        const bool originalDepthTest = glIsEnabled(GL_DEPTH_TEST);
        const auto originalRenderbuffer = integer(GL_RENDERBUFFER_BINDING);
        GLuint host_depth = 0;
        glGenRenderbuffers(1, &host_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, host_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferRenderbuffer(
            GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, host_depth);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glEnable(GL_DEPTH_TEST);
        constexpr std::array<float, 4> sentinel{1.F, 0.F, 0.F, 1.F};
        glClearBufferfv(GL_COLOR, 0, sentinel.data());
        const auto hostState = [&] {
            CHECK(integer(GL_DRAW_FRAMEBUFFER_BINDING) ==
                  static_cast<GLint>(layers.target.framebuffer));
            CHECK(integer(GL_RENDERBUFFER_BINDING) == static_cast<GLint>(host_depth));
            CHECK(integer(GL_DEPTH_FUNC) == GL_GREATER);
            CHECK(integer(GL_DEPTH_WRITEMASK) == GL_FALSE);
            CHECK(glIsEnabled(GL_DEPTH_TEST));
            GLint color = 0, depth = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &color);
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &depth);
            CHECK(color == static_cast<GLint>(layers.target.texture));
            CHECK(depth == static_cast<GLint>(host_depth));
        };
        const auto rejected = [&](const Source &source, const Target &target) {
            CHECK(!instance.render(source, target, true, error));
            CHECK(near(pixel(layers.target, 32, 32), {255, 0, 0, 255}));
            hostState();
        };
        instance.advance({.tick = 1});
        auto bad = layers.target;
        bad.private_output.reset();
        rejected(layers.source, bad);
        bad = layers.target;
        bad.framebuffer = 0;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.texture = 0;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.composite = true;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.clear_before_render = false;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.texture = layers.source.texture;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.private_output = PrivateOutput{width / 2, height, width * height * 4};
        rejected(layers.source, bad);
        bad = layers.target;
        bad.origin_x = 1;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.private_output->ancillary_bytes = width * height * 4 - 1;
        rejected(layers.source, bad);
        bad = layers.target;
        bad.private_output->ancillary_bytes = MAX_INSTANCE_BYTES;
        rejected(layers.source, bad);
        auto alias = layers.source;
        alias.texture = layers.target.texture;
        rejected(alias, layers.target);

        GLuint mip = 0;
        glGenTextures(1, &mip);
        glBindTexture(GL_TEXTURE_2D, mip);
        glTexStorage2D(GL_TEXTURE_2D, 2, GL_RGBA8, width * 2, height * 2);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mip, 1);
        glClearBufferfv(GL_COLOR, 0, sentinel.data());
        bad = layers.target;
        bad.texture = mip;
        CHECK(!instance.render(layers.source, bad, true, error));
        CHECK(near(pixel(bad, 32, 32), {255, 0, 0, 255}));
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, layers.target.texture, 0);
        glDeleteTextures(1, &mip);
        hostState();

        driver_probe::capture_draw_framebuffer = true;
        CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
        driver_probe::capture_draw_framebuffer = false;
        const auto privateFbo = driver_probe::draw_framebuffer;
        CHECK(privateFbo != 0 && privateFbo != static_cast<GLint>(layers.target.framebuffer));
        CHECK(near(pixel(layers.target, 23, 32), {14, 206, 92, 255}));
        CHECK(near(pixel(layers.target, 40, 32), {20, 110, 242, 255}));
        CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
        hostState();
        if (privateFbo && privateFbo != static_cast<GLint>(layers.target.framebuffer)) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(privateFbo));
            GLint type = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                &type);
            CHECK(type == GL_NONE);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        }
        driver_probe::fail_draw = true;
        CHECK(!instance.render(layers.source, layers.target, false, error));
        hostState();
        if (privateFbo && privateFbo != static_cast<GLint>(layers.target.framebuffer)) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(privateFbo));
            GLint type = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                &type);
            CHECK(type == GL_NONE);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        }

        Layers larger{96, 64};
        larger.target.clear_before_render = true;
        larger.target.private_output = PrivateOutput{96, 64, MAX_INSTANCE_BYTES};
        CHECK(!instance.render(larger.source, larger.target, false, error));
        larger.target.private_output = PrivateOutput{96, 64, 96 * 64 * 4};
        CHECK(checked(instance.render(larger.source, larger.target, false, error), error));
        CHECK(near(pixel(larger.target, 60, 32), {20, 110, 242, 255}));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        CHECK(checked(instance.render(layers.source, layers.target, false, error), error));
        CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
        hostState();

        auto distinct = package;
        distinct.passes[1].depth_attachment->name = "other_depth";
        distinct.passes[1].depth_attachment->clear = true;
        distinct.passes[1].depth_attachment->write = true;
        Program other_program;
        Instance other_instance;
        if (checked(other_program.initialize(std::move(distinct), {}, error, eglGetProcAddress),
                error) &&
            checked(other_instance.initialize(other_program, width, height, error), error)) {
            other_instance.advance({.tick = 1});
            CHECK(checked(other_instance.render(layers.source, layers.target, true, error), error));
            CHECK(near(pixel(layers.target, 40, 32), {14, 206, 92, 255}));
            CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
            hostState();

            // Fail the second group's replacement after the first candidate was allocated.
            const auto initial = other_instance.statistics();
            const auto initialCapacity = MAX_INSTANCE_BYTES - initial.allocated_bytes;
            CHECK(other_instance.fits_ancillary(initialCapacity, 0));
            CHECK(!other_instance.fits_ancillary(initialCapacity, 1));
            driver_probe::renderbuffers_until_failure = 2;
            CHECK(!other_instance.render(larger.source, larger.target, false, error));
            CHECK(std::exchange(driver_probe::renderbuffers_until_failure, 0) == 0);
            CHECK(other_instance.statistics().allocations == initial.allocations);
            CHECK(!other_instance.fits_ancillary(initialCapacity, 1));
            hostState();
            CHECK(
                checked(other_instance.render(layers.source, layers.target, false, error), error));
            CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
            CHECK(other_instance.statistics().allocations == initial.allocations);

            CHECK(
                checked(other_instance.render(larger.source, larger.target, false, error), error));
            constexpr std::uint64_t growth = 2 * (96 - width) * height * 4;
            CHECK(other_instance.statistics().allocations == initial.allocations + 2);
            CHECK(other_instance.fits_ancillary(initialCapacity - growth, 0));
            CHECK(!other_instance.fits_ancillary(initialCapacity - growth, 1));
            hostState();
        }

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(originalRenderbuffer));
        glDeleteRenderbuffers(1, &host_depth);
        glDepthFunc(static_cast<GLenum>(originalDepthFunc));
        glDepthMask(static_cast<GLboolean>(originalDepthMask));
        if (originalDepthTest)
            glEnable(GL_DEPTH_TEST);
        else
            glDisable(GL_DEPTH_TEST);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void private_output_depth_float_color() {
        constexpr unsigned width = 64, height = 64;
        Layers layers{width, height};
        const auto rgba8 = layers.target.texture;
        const auto floatColor = texture(width, height, nullptr, GL_RGBA16F);
        glBindFramebuffer(GL_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, floatColor, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            layers.target.texture = floatColor;
            layers.target.clear_before_render = true;
            layers.target.private_output = PrivateOutput{width, height, width * height * 8};
            Program program;
            Instance instance;
            std::string error;
            if (checked(program.initialize(output_depth_layers(), {}, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, width, height, error), error)) {
                instance.advance({.tick = 1});
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                glBindFramebuffer(GL_FRAMEBUFFER, layers.target.framebuffer);
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rgba8, 0);
                auto copy_target = layers.target;
                copy_target.texture = rgba8;
                copy_target.private_output.reset();
                copy_target.clear_before_render = false;
                const Source floatSource{floatColor, width, height};
                Program copy_program;
                Instance copy_instance;
                if (checked(
                        copy_program.initialize(simple(), {}, error, eglGetProcAddress), error) &&
                    checked(copy_instance.initialize(copy_program, width, height, error), error)) {
                    copy_instance.advance({.tick = 1});
                    CHECK(checked(
                        copy_instance.render(floatSource, copy_target, true, error), error));
                    CHECK(near(pixel(copy_target, 40, 32), {20, 110, 242, 255}));
                }
                std::fprintf(stderr, "Private output depth: RGBA16F executed\n");
            }
            layers.target.texture = rgba8;
        } else {
            std::fprintf(
                stderr, "Private output depth: RGBA16F framebuffer unsupported; skipped\n");
        }
        glBindFramebuffer(GL_FRAMEBUFFER, layers.target.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rgba8, 0);
        glDeleteTextures(1, &floatColor);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void private_output_depth_shares_owned_group_and_rejects_extent_mismatch() {
        auto package = output_depth_layers();
        package.passes[0].outputs = {{ResourceKind::Texture, 0, Side::Single}};
        Program program;
        Instance instance;
        std::string error;
        if (!checked(program.initialize(std::move(package), {}, error, eglGetProcAddress), error) ||
            !checked(instance.initialize(program, 64, 64, error), error))
            return;
        Layers larger{96, 64};
        larger.target.clear_before_render = true;
        larger.target.private_output = PrivateOutput{96, 64, 96 * 64 * 4};
        constexpr std::array<float, 4> red{1.F, 0.F, 0.F, 1.F};
        glClearBufferfv(GL_COLOR, 0, red.data());
        instance.advance({.tick = 1});
        const auto before = instance.statistics().draws;
        CHECK(!instance.render(larger.source, larger.target, true, error));
        CHECK(instance.statistics().draws == before);
        CHECK(near(pixel(larger.target, 48, 32), {255, 0, 0, 255}));
        Layers matching{64, 64};
        matching.target.clear_before_render = true;
        constexpr std::uint64_t limit = MAX_INSTANCE_BYTES - 2 * (64 * 64 * 4);
        matching.target.private_output = PrivateOutput{64, 64, limit + 1};
        glClearBufferfv(GL_COLOR, 0, red.data());
        CHECK(!instance.render(matching.source, matching.target, true, error));
        CHECK(instance.statistics().draws == before);
        CHECK(near(pixel(matching.target, 32, 32), {255, 0, 0, 255}));
        matching.target.private_output = PrivateOutput{64, 64, limit};
        CHECK(checked(instance.render(matching.source, matching.target, true, error), error));
        CHECK(near(pixel(matching.target, 40, 32), {0, 0, 0, 0}));
        CHECK(near(pixel(matching.target, 27, 32), {245, 46, 138, 255}));
        auto half_size = output_depth_layers();
        half_size.passes[0].outputs = {{ResourceKind::Texture, 0, Side::Single}};
        half_size.textures[0].size.scale = {.5F, .5F};
        Program half_program;
        Instance half_instance;
        if (checked(half_program.initialize(std::move(half_size), {}, error, eglGetProcAddress),
                error) &&
            checked(half_instance.initialize(half_program, 64, 64, error), error)) {
            matching.target.private_output = PrivateOutput{64, 64, 64 * 64 * 4};
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, matching.target.framebuffer);
            glClearBufferfv(GL_COLOR, 0, red.data());
            half_instance.advance({.tick = 1});
            const auto draws = half_instance.statistics().draws;
            CHECK(!half_instance.render(matching.source, matching.target, true, error));
            CHECK(half_instance.statistics().draws == draws);
            CHECK(near(pixel(matching.target, 32, 32), {255, 0, 0, 255}));
        }
    }

    void private_output_depth_context_recreation() {
        const auto display = eglGetCurrentDisplay();
        const auto original = eglGetCurrentContext();
        const auto drawSurface = eglGetCurrentSurface(EGL_DRAW);
        const auto readSurface = eglGetCurrentSurface(EGL_READ);
        EGLint config_id = 0, count = 0;
        EGLConfig config{};
        CHECK(display != EGL_NO_DISPLAY && original != EGL_NO_CONTEXT);
        if (display == EGL_NO_DISPLAY || original == EGL_NO_CONTEXT) return;
        CHECK(eglQueryContext(display, original, EGL_CONFIG_ID, &config_id) == EGL_TRUE);
        const std::array<EGLint, 3> attributes{EGL_CONFIG_ID, config_id, EGL_NONE};
        CHECK(eglChooseConfig(display, attributes.data(), &config, 1, &count) == EGL_TRUE &&
              count == 1);
        if (count != 1) return;
        const std::array<EGLint, 3> contextAttributes{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes.data());
        CHECK(context != EGL_NO_CONTEXT);
        if (context == EGL_NO_CONTEXT) return;
        const bool firstCurrent =
            eglMakeCurrent(display, drawSurface, readSurface, context) == EGL_TRUE;
        CHECK(firstCurrent);
        if (!firstCurrent) {
            eglDestroyContext(display, context);
            return;
        }
        Program program;
        Instance instance;
        std::string error;
        {
            Layers layers{64, 64};
            layers.target.clear_before_render = true;
            layers.target.private_output = PrivateOutput{64, 64, 64 * 64 * 4};
            const bool ready =
                checked(program.initialize(output_depth_layers(), {}, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, 64, 64, error), error);
            if (ready) {
                instance.advance({.tick = 1});
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 40, 32), {20, 110, 242, 255}));
                program.abandon();
                CHECK(!instance.render(layers.source, layers.target, false, error));
                CHECK(near(pixel(layers.target, 40, 32), {20, 110, 242, 255}));
            }
            instance.abandon();
            program.abandon();
        }
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
        CHECK(eglDestroyContext(display, context) == EGL_TRUE);
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes.data());
        CHECK(context != EGL_NO_CONTEXT);
        const bool secondCurrent =
            context != EGL_NO_CONTEXT &&
            eglMakeCurrent(display, drawSurface, readSurface, context) == EGL_TRUE;
        CHECK(secondCurrent);
        if (secondCurrent) {
            Layers layers{64, 64};
            layers.target.clear_before_render = true;
            layers.target.private_output = PrivateOutput{64, 64, 64 * 64 * 4};
            const bool ready =
                checked(program.initialize(output_depth_layers(), {}, error, eglGetProcAddress),
                    error) &&
                checked(instance.initialize(program, 64, 64, error), error);
            if (ready) {
                instance.advance({.tick = 1});
                CHECK(checked(instance.render(layers.source, layers.target, true, error), error));
                CHECK(near(pixel(layers.target, 27, 32), {245, 46, 138, 255}));
            }
            instance.release();
            program.release();
        }
        CHECK(eglMakeCurrent(display, drawSurface, readSurface, original) == EGL_TRUE);
        if (context != EGL_NO_CONTEXT) CHECK(eglDestroyContext(display, context) == EGL_TRUE);
    }

    using Texel = std::array<float, 4>;
    constexpr Pixel SENTINEL{9, 18, 27, 36};

    void fill_target(const Target &target, const Pixel &value) {
        const auto before = integer(GL_DRAW_FRAMEBUFFER_BINDING);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
        glClearColor(value[0] / 255.F, value[1] / 255.F, value[2] / 255.F, value[3] / 255.F);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(before));
    }

    bool target_is(const Target &target, const Pixel &value) {
        bool same = true;
        for (int y = 0; y < static_cast<int>(target.height); ++y)
            for (int x = 0; x < static_cast<int>(target.width); ++x)
                same = near(pixel(target, x, y), value) && same;
        return same;
    }

    // Columns left of `covered` carry `colour`; every other pixel keeps the sentinel.
    void check_columns(const Target &target, int covered, const Pixel &colour) {
        for (int y = 0; y < static_cast<int>(target.height); ++y)
            for (int x = 0; x < static_cast<int>(target.width); ++x)
                CHECK(near(pixel(target, x, y), x < covered ? colour : SENTINEL));
    }

    // Row 0 source, row 1 destination colour, row 2 quad extent (column 0 of each row).
    std::vector<Texel> quad_inventory(std::size_t rows, const Texel &destination, float extent) {
        std::vector<Texel> texels(rows * 4, Texel{0, 0, 0, 1});
        texels[4] = destination;
        texels[8] = Texel{extent, 0, 0, 0};
        return texels;
    }

    Frame workspace_frame(std::uint64_t tick) {
        Frame frame;
        frame.tick = tick;
        frame.event = Event::Workspace;
        frame.progress = 0.5F;
        return frame;
    }

    // Owns the borrowed workspace views and scene; keep it alive for every render and
    // keep any inventory vector assigned to scene.inventory alive too (it is a span).
    struct QuadScene {
        std::array<GLuint, WORKSPACE_VIEW_COUNT> views{};
        WorkspaceSceneInputs scene{};

        QuadScene() {
            const Pixel white{255, 255, 255, 255};
            for (std::uint16_t index : {1, 2, 3, 4, 6, 7, 8, 9})
                views[index] = texture(1, 1, &white);
        }
        ~QuadScene() {
            for (GLuint view : views) glDeleteTextures(1, &view);
        }
        QuadScene(const QuadScene &) = delete;
        QuadScene &operator=(const QuadScene &) = delete;

        Source source_of(const Layers &layers) {
            Source source = layers.source;
            source.workspace_views = views;
            source.workspace_scene = &scene;
            return source;
        }
    };

    Package quad_package() {
        auto package = simple();
        package.version = 2;
        package.events = {Event::Workspace};
        package.workspace_capture.profile = WorkspaceCaptureProfile::SceneStack;
        package.workspace_capture.scene = WorkspaceScene::ItemCards;
        package.meshes = {Mesh{.name = "quad", .count = 6}};
        package.passes[0].vertex = R"(
out vec2 hypr_uv;
void main() {
    const vec2 corner[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
        vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 p = corner[gl_VertexID];
    hypr_uv = p;
    float extent = texelFetch(inventory, ivec2(0, 2), 0).x;
    gl_Position = vec4(mix(-1.0, 2.0 * extent - 1.0, p.x), mix(-1.0, 1.0, p.y), 0.0, 1.0);
}
)";
        package.passes[0].fragment = R"(
layout(location=0) out vec4 color;
void main() { color = texelFetch(inventory, ivec2(0, 1), 0) + max(hypr_progress - 1.0, 0.0) * texelFetch(before, ivec2(0, 0), 0); }
)";
        package.passes[0].mesh = 0;
        package.passes[0].clear = false;
        package.passes[0].inputs = {
            {"inventory", {ResourceKind::WorkspaceInventory, 0, Side::Single}},
            {"before", {ResourceKind::WorkspaceView, 1, Side::Single}}};
        return package;
    }

    Package previews_package() {
        auto package = quad_package();
        package.passes[0].vertex = R"(
out vec2 hypr_uv;
void main() {
    const vec2 corner[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
        vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 p = corner[gl_VertexID];
    hypr_uv = p;
    vec2 placed = hypr_item_rect.xy + p * hypr_item_rect.zw;
    gl_Position = vec4(placed * 2.0 - 1.0, 0.0, 1.0);
}
)";
        package.passes[0].fragment = R"(
layout(location=0) out vec4 color;
void main() {
    float tone = texelFetch(inventory, ivec2(0, int(hypr_item_state.x)), 0).x;
    color = vec4(tone, hypr_item_state.y, hypr_item_image_rect.z, hypr_item_images.x + 0.5 * hypr_item_images.y)
        + max(hypr_progress - 1.0, 0.0) * texelFetch(before, ivec2(0, 0), 0);
}
)";
        package.passes[0].workspace_items = WorkspaceItems::Previews;
        return package;
    }

    void workspace_inventory_quad_covers_only_its_extent() {
        // Two triangles scaled by the row-2 extent: columns 0-1 take row 1's colour,
        // columns 2-3 keep the sentinel the target was filled with.
        Layers layers(4, 4);
        QuadScene workspace;
        const auto rows = quad_inventory(4, {0.5F, 0.25F, 0.75F, 1.F}, 0.5F);
        workspace.scene.inventory = rows;
        const Source source = workspace.source_of(layers);
        Program program;
        Instance instance;
        std::string error;
        if (checked(program.initialize(quad_package(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error)) {
            fill_target(layers.target, SENTINEL);
            instance.advance(workspace_frame(1));
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            check_columns(layers.target, 2, {128, 64, 191, 255});
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void workspace_previews_route_each_uniform_set_to_its_item() {
        // Per item: state.x picks the inventory row (red), state.y is green, image_rect.z is
        // blue, images feeds alpha. rect places each quad. Columns 2-3 and 6-7 keep the sentinel.
        Layers layers(8, 4);
        QuadScene workspace;
        std::vector<Texel> rows(6 * 4, Texel{0, 0, 0, 1});
        rows[3 * 4] = {0.25F, 0, 0, 1};
        rows[4 * 4] = {0.75F, 0, 0, 1};
        workspace.scene.inventory = rows;
        std::vector<WorkspaceSceneItem> items(2);
        items[0].state = {3.F, 0.5F, 1.F, 4.F};
        items[0].rect = {0.F, 0.F, 0.25F, 1.F};
        items[0].image_rect = {0.F, 0.F, 1.F, 1.F};
        items[0].images = {1.F, 0.F, 0.F, 0.F};
        items[1].state = {4.F, 0.25F, 1.F, 4.F};
        items[1].rect = {0.5F, 0.F, 0.25F, 1.F};
        items[1].image_rect = {0.25F, 0.F, 0.5F, 1.F};
        items[1].images = {0.F, 1.F, 0.F, 0.F};
        workspace.scene.previews = items;
        const Source source = workspace.source_of(layers);
        Program program;
        Instance instance;
        std::string error;
        if (checked(program.initialize(previews_package(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 8, 4, error), error)) {
            fill_target(layers.target, SENTINEL);
            instance.advance(workspace_frame(1));
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            for (int y = 0; y < 4; ++y) {
                CHECK(near(pixel(layers.target, 0, y), {64, 128, 255, 255}));
                CHECK(near(pixel(layers.target, 1, y), {64, 128, 255, 255}));
                CHECK(near(pixel(layers.target, 2, y), SENTINEL));
                CHECK(near(pixel(layers.target, 3, y), SENTINEL));
                CHECK(near(pixel(layers.target, 4, y), {191, 64, 128, 128}));
                CHECK(near(pixel(layers.target, 5, y), {191, 64, 128, 128}));
                CHECK(near(pixel(layers.target, 6, y), SENTINEL));
                CHECK(near(pixel(layers.target, 7, y), SENTINEL));
            }
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void workspace_inventory_reupload_on_one_instance() {
        Layers layers(4, 4);
        QuadScene workspace;
        const auto four = quad_inventory(4, {0.5F, 0.25F, 0.75F, 1.F}, 0.5F);
        const auto six = quad_inventory(6, {0.25F, 0.75F, 0.5F, 1.F}, 0.75F);
        const auto three = quad_inventory(3, {0.75F, 0.5F, 0.25F, 1.F}, 0.25F);
        const Source source = workspace.source_of(layers);
        Program program;
        Instance instance;
        std::string error;
        if (checked(program.initialize(quad_package(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error)) {
            const auto draw = [&](const std::vector<Texel> &rows, std::uint64_t tick) {
                workspace.scene.inventory = rows;
                fill_target(layers.target, SENTINEL);
                instance.advance(workspace_frame(tick));
                return checked(instance.render(source, layers.target, true, error), error);
            };
            if (draw(four, 1)) check_columns(layers.target, 2, {128, 64, 191, 255});
            if (draw(six, 2)) check_columns(layers.target, 3, {64, 191, 128, 255});
            if (draw(three, 3)) check_columns(layers.target, 1, {191, 128, 64, 255});
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void workspace_invalid_inventory_fails_without_touching_target() {
        Layers layers(4, 4);
        QuadScene workspace;
        const auto valid = quad_inventory(4, {0.5F, 0.25F, 0.75F, 1.F}, 0.5F);
        auto notANumber = valid;
        notANumber[4][0] = std::numeric_limits<float>::quiet_NaN();
        const std::vector<Texel> none;
        const std::vector<Texel> oneRow(4, Texel{0, 0, 0, 1});
        const std::vector<Texel> nineTexels(9, Texel{0, 0, 0, 1});
        const auto tooMany = quad_inventory(4097, {0.5F, 0.25F, 0.75F, 1.F}, 0.5F);
        const Source source = workspace.source_of(layers);
        Program program;
        Instance instance;
        std::string error;
        if (checked(program.initialize(quad_package(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error)) {
            std::uint64_t tick = 1;
            const auto renderRows = [&](const std::vector<Texel> &rows) {
                workspace.scene.inventory = rows;
                error.clear();
                fill_target(layers.target, SENTINEL);
                instance.advance(workspace_frame(tick++));
                return instance.render(source, layers.target, true, error);
            };
            const std::array<const std::vector<Texel> *, 5> invalid{
                &none, &oneRow, &nineTexels, &notANumber, &tooMany};
            for (const std::vector<Texel> *rows : invalid) {
                CHECK(!renderRows(*rows));
                CHECK(!error.empty());
                CHECK(target_is(layers.target, SENTINEL));
            }
            CHECK(checked(renderRows(valid), error));
            check_columns(layers.target, 2, {128, 64, 191, 255});
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }

    void workspace_render_restores_texture_unit_state() {
        Layers layers(4, 4);
        QuadScene workspace;
        const auto rows = quad_inventory(4, {0.5F, 0.25F, 0.75F, 1.F}, 0.5F);
        workspace.scene.inventory = rows;
        const Source source = workspace.source_of(layers);
        const Pixel known{200, 100, 50, 255};
        Program program;
        Instance instance;
        std::string error;
        GLuint bound = 0;
        if (checked(program.initialize(quad_package(), {}, error, eglGetProcAddress), error) &&
            checked(instance.initialize(program, 4, 4, error), error)) {
            bound = texture(1, 1, &known);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, bound);
            // The host may also leave its own upload layout and buffer bound.
            GLuint unpack = 0;
            glGenBuffers(1, &unpack);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack);
            glBufferData(GL_PIXEL_UNPACK_BUFFER, 1024, nullptr, GL_STREAM_DRAW);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
            fill_target(layers.target, SENTINEL);
            instance.advance(workspace_frame(1));
            CHECK(checked(instance.render(source, layers.target, true, error), error));
            check_columns(layers.target, 2, {128, 64, 191, 255});
            CHECK(integer(GL_ACTIVE_TEXTURE) == static_cast<GLint>(GL_TEXTURE3));
            CHECK(integer(GL_TEXTURE_BINDING_2D) == static_cast<GLint>(bound));
            CHECK(integer(GL_PIXEL_UNPACK_BUFFER_BINDING) == static_cast<GLint>(unpack));
            CHECK(integer(GL_UNPACK_ROW_LENGTH) == 7);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glDeleteBuffers(1, &unpack);
            glActiveTexture(GL_TEXTURE0);
        }
        glDeleteTextures(1, &bound);
        CHECK(glGetError() == GL_NO_ERROR);
    }

}  // namespace

int main(int argc, char *const *argv) {
    const bool requireEs30 = argc == 2 && std::string_view(argv[1]) == "--require-es30";
    const gl_harness::CContext context(32, 32);
    if (!context.valid()) {
        return 77;
    }
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    (void)std::fprintf(stderr, "%s | %s\n", version, renderer);
    if (argc == 2 && std::string_view(argv[1]) == "--require-5060" &&
        (!renderer || !std::string_view(renderer).starts_with("NVIDIA GeForce RTX 5060 Ti/"))) {
        (void)std::fprintf(stderr, "test requires the RTX 5060 Ti; no tests executed\n");
        return 77;
    }
    if (requireEs30 && (integer(GL_MAJOR_VERSION) != 3 || integer(GL_MINOR_VERSION) != 0)) {
        (void)std::fprintf(stderr, "test requires an actual GLES 3.0 context\n");
        return 77;
    }
    immutable_volume_sampling_and_host_state();
    immutable_half_float_sampling();
    physical_window_coordinates();
    cloned_raster_passes_share_link_but_not_placement_uniforms();
    source_subrect_orientation_and_aliases();
    named_source_sampling_preserves_crop_and_validation();
    workspace_views_are_borrowed_and_validated_before_ticks();
    environment_borrows_only_nonaliased_images_and_clears_old_batches();
    borrowed_target_origin_clips_draw_and_clear();
    in_place_presentation_blends_only_damaged_pixels();
    empty_raster_pass_preserves_pixels_but_not_required_clears();
    owned_texture_custom_blends_and_restore_state();
    multipass_ticks_resize_and_independent_instances();
    mutable_texture_capacity_reads_last_texel();
    fixed_simulation_storage_survives_source_resize();
    mrt_dimensions_are_checked_after_capture_size_resolution();
    source_free_transient_render_and_committed_replay();
    render_only_failure_preserves_committed_and_pending_simulation();
    compute_instances_keep_authorized_state_and_generation();
    compute_instance_teardown_preserves_sibling_on_unavailable_context();
    owner_proof_controls_program_and_instance_deletion();
    feedback_instancing_uniform_blocks_and_host_state();
    transient_feedback_requires_exact_complete_capture();
    feedback_storage_is_rebound_sequentially_for_uniform_and_vertex_inputs();
    failed_preparation_preserves_generation_and_checks_gpu_limits();
    float_outputs_follow_actual_framebuffer_support();
    unsupported_combinations_stop_before_full_storage_and_asset_upload();
    raster_outputs_must_match_the_manifest_locations_and_types();
    indexed_color_state_is_preserved_during_prepare_and_mrt_draws();
    private_depth_occludes_geometry_without_touching_caller_depth();
    shared_depth_layers_render_and_replay_without_borrowing_host_depth();
    private_output_depth_preserves_host_and_rejects_invalid_targets();
    private_output_depth_float_color();
    private_output_depth_context_recreation();
    private_output_depth_shares_owned_group_and_rejects_extent_mismatch();
    full_source_edges_ignore_borrowed_sampler_state();
    workspace_inventory_quad_covers_only_its_extent();
    workspace_previews_route_each_uniform_set_to_its_item();
    workspace_inventory_reupload_on_one_instance();
    workspace_invalid_inventory_fails_without_touching_target();
    workspace_render_restores_texture_unit_state();
    return g_failures == 0 ? 0 : 1;
}

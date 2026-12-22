// P3 Phase D3a tests for the GLES 2.0 3D-texture atlas.
//
// Modes:
//   (no argument)  layout, repack and shader-generation unit tests; no context.
//   --atlas-es2    real ES 2.0 context: the generated helper must reproduce a
//                  float64 CPU reference sampler on a shared coordinate grid.
//   --compare      real ES 3.0 context: hardware texture(sampler3D, p) must
//                  match the atlas helper on the same grid, then an ES >= 2.0
//                  context runs the helper over the identical framebuffer.
// A mode that cannot get the requested context version prints GL_VERSION and
// exits 77.
//
// Linear-filter bounds. The grid below uses coordinates whose wrap and scale
// by the volume size are exact in binary (multiples of 1/16 of 8) or within
// one float32 ulp of such a value, so the helper (highp float32) and the
// hardware filter derive identical per-axis weights: for --compare the only
// divergence is mix evaluation order and the independent float->ubyte
// rounding, hence |hardware - atlas| <= 1 LSB, and even an implementation
// that quantises bilinear weights to 8 fractional bits stays under one LSB
// (3 axes * 2^-9 * 1 texel span < 0.01 LSB). For --atlas-es2 the CPU
// reference evaluates the same formula in float64, again <= 1 LSB. Nearest
// filtering selects whole texels on both sides and must match exactly.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "Check.hpp"
#include "gl/Gles2TextureAtlas.hpp"

namespace {
    using hyprimate::gl::generate_gles2_volume_sampler;
    using hyprimate::gl::Gles2TextureAtlasLayout;
    using hyprimate::gl::Gles2VolumeDescriptor;
    using hyprimate::gl::Gles2VolumeFilter;
    using hyprimate::gl::Gles2VolumeWrap;
    using hyprimate::gl::plan_gles2_texture_atlas;
    using hyprimate::gl::repack_gles2_volume_r8;
    using hyprimate::gl::upload_gles2_texture_atlas;

    // ---- Shared fixture ----

    // 16 coordinates per axis: far outside [0, 1) on every axis, exactly on
    // texel edges (k/8) and centres ((k + 0.5)/8), just across the wrap
    // boundary, and three values that are not binary-exact so that weight
    // precision is exercised. 16^3 = 4096 samples fill a 64x64 framebuffer.
    constexpr float K_GRID[16] = {-2.5F,
        -0.5F,
        -0.0625F,
        0.0F,
        0.0625F,
        0.125F,
        0.4375F,
        0.5F,
        0.5625F,
        0.9375F,
        1.0F,
        1.0625F,
        0.19F,
        0.31F,
        2.73F,
        5.13F};
    constexpr std::string_view K_GRID_TEXT[16] = {"-2.5",
        "-0.5",
        "-0.0625",
        "0.0",
        "0.0625",
        "0.125",
        "0.4375",
        "0.5",
        "0.5625",
        "0.9375",
        "1.0",
        "1.0625",
        "0.19",
        "0.31",
        "2.73",
        "5.13"};
    constexpr int K_GRID_SIDE = 64;  // K_GRID_SIDE^2 >= 16^3

    constexpr std::uint32_t K_VOLUME_SIZE = 8;

    [[nodiscard]] std::vector<std::uint8_t> make_volume() {
        std::vector<std::uint8_t> volume(
            static_cast<std::size_t>(K_VOLUME_SIZE) * K_VOLUME_SIZE * K_VOLUME_SIZE);
        std::uint32_t state = 0x1234567U;
        for (std::uint8_t &byte : volume) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            byte = static_cast<std::uint8_t>(state >> 8);
        }
        return volume;
    }

    [[nodiscard]] Gles2VolumeDescriptor make_descriptor(
        Gles2VolumeFilter filter, std::array<Gles2VolumeWrap, 3> wrap) {
        return Gles2VolumeDescriptor{
            K_VOLUME_SIZE, K_VOLUME_SIZE, K_VOLUME_SIZE, filter, wrap, false};
    }

    // ---- CPU reference sampler (float64) ----

    [[nodiscard]] double wrap_axis(double coordinate, Gles2VolumeWrap mode) {
        switch (mode) {
            case Gles2VolumeWrap::Repeat:
                return coordinate - std::floor(coordinate);
            case Gles2VolumeWrap::ClampToEdge:
                return coordinate < 0.0 ? 0.0 : (coordinate > 1.0 ? 1.0 : coordinate);
            case Gles2VolumeWrap::MirroredRepeat: {
                const double folded = coordinate - 2.0 * std::floor(coordinate / 2.0);
                return folded < 1.0 ? folded : 2.0 - folded;
            }
        }
        return 0.0;
    }

    struct AxisTap {
        double lo;
        double hi;
        double weight;
    };

    // GLSL mod(): x - y * floor(x / y); std::fmod would keep the dividend's
    // sign, which matters for the repeat wrap of a negative floor index.
    [[nodiscard]] double glsl_mod(double x, double y) {
        return x - y * std::floor(x / y);
    }

    [[nodiscard]] AxisTap axis_tap(
        double coordinate, std::uint32_t size, Gles2VolumeWrap mode, Gles2VolumeFilter filter) {
        const double wrapped = wrap_axis(coordinate, mode);
        // Texel i is centred at (i + 0.5) / N: nearest picks floor(c * N),
        // linear interpolates from c * N - 0.5.
        const double texel =
            wrapped * static_cast<double>(size) - (filter == Gles2VolumeFilter::Linear ? 0.5 : 0.0);
        double raw = std::floor(texel);
        if (filter == Gles2VolumeFilter::Nearest && raw > static_cast<double>(size) - 1.0)
            raw = static_cast<double>(size) - 1.0;
        const bool repeat = mode == Gles2VolumeWrap::Repeat;
        double lo = raw;
        if (filter == Gles2VolumeFilter::Linear) {
            lo = repeat ? glsl_mod(raw, static_cast<double>(size)) : std::max(raw, 0.0);
        }
        const double hi = repeat ? glsl_mod(raw + 1.0, static_cast<double>(size))
                                 : std::min(raw + 1.0, static_cast<double>(size) - 1.0);
        return AxisTap{lo, hi, texel - raw};
    }

    [[nodiscard]] std::uint8_t reference_sample(const std::vector<std::uint8_t> &volume,
        const Gles2VolumeDescriptor &descriptor,
        double x,
        double y,
        double z) {
        const AxisTap tapX = axis_tap(x, descriptor.width, descriptor.wrap[0], descriptor.filter);
        const AxisTap tapY = axis_tap(y, descriptor.height, descriptor.wrap[1], descriptor.filter);
        const AxisTap tapZ = axis_tap(z, descriptor.depth, descriptor.wrap[2], descriptor.filter);
        const auto texel = [&](double xi, double yi, double zi) {
            const std::size_t index =
                static_cast<std::size_t>(zi) * descriptor.height * descriptor.width +
                static_cast<std::size_t>(yi) * descriptor.width + static_cast<std::size_t>(xi);
            return volume[index] / 255.0;
        };
        double value = 0.0;
        if (descriptor.filter == Gles2VolumeFilter::Nearest) {
            value = texel(tapX.lo, tapY.lo, tapZ.lo);
        } else {
            for (int corner = 0; corner < 8; ++corner) {
                const double xi = (corner & 1) ? tapX.hi : tapX.lo;
                const double yi = (corner & 2) ? tapY.hi : tapY.lo;
                const double zi = (corner & 4) ? tapZ.hi : tapZ.lo;
                const double wx = (corner & 1) ? tapX.weight : 1.0 - tapX.weight;
                const double wy = (corner & 2) ? tapY.weight : 1.0 - tapY.weight;
                const double wz = (corner & 4) ? tapZ.weight : 1.0 - tapZ.weight;
                value += wx * wy * wz * texel(xi, yi, zi);
            }
        }
        return static_cast<std::uint8_t>(std::lround(255.0 * value));
    }

    void require_gl(const char *what) {
        const GLenum status = glGetError();
        if (status != GL_NO_ERROR) {
            throw std::runtime_error(
                std::string(what) + " raised GL error 0x" + std::to_string(status));
        }
    }

    GLuint build_program(std::string_view vertex,
        std::string_view fragment,
        std::initializer_list<const char *> attributes) {
        const auto compile = [](GLenum stage, std::string_view source) {
            const GLuint shader = glCreateShader(stage);
            const char *text = source.data();
            const GLint length = static_cast<GLint>(source.size());
            glShaderSource(shader, 1, &text, &length);
            glCompileShader(shader);
            GLint compiled = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_FALSE) {
                char log[2048] = {};
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                glDeleteShader(shader);
                throw std::runtime_error(std::string("shader compile failed: ") + log);
            }
            return shader;
        };
        const GLuint program = glCreateProgram();
        const GLuint vertexShader = compile(GL_VERTEX_SHADER, vertex);
        const GLuint fragmentShader = compile(GL_FRAGMENT_SHADER, fragment);
        glAttachShader(program, vertexShader);
        glAttachShader(program, fragmentShader);
        GLint location = 0;
        for (const char *name : attributes) glBindAttribLocation(program, location++, name);
        glLinkProgram(program);
        glDeleteShader(vertexShader);
        glDeleteShader(fragmentShader);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked == GL_FALSE) {
            char log[2048] = {};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            glDeleteProgram(program);
            throw std::runtime_error(std::string("program link failed: ") + log);
        }
        return program;
    }
    // ---- Unit tests (no context) ----

    [[nodiscard]] std::size_t count_occurrences(std::string_view text, std::string_view needle) {
        std::size_t count = 0;
        for (std::size_t at = text.find(needle); at != std::string_view::npos;
            at = text.find(needle, at + needle.size()))
            ++count;
        return count;
    }

    void plan_tests() {
        // 32^3 (the smoke noise volume) at the ES2 minimum of 2048:
        // the minimax layout is 6 tiles per row -> 192x192.
        const Gles2VolumeDescriptor smoke{32,
            32,
            32,
            Gles2VolumeFilter::Linear,
            std::array<Gles2VolumeWrap, 3>{
                Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
            false};
        const auto layout = plan_gles2_texture_atlas(smoke, 2048);
        CHECK(layout.has_value());
        if (layout) {
            CHECK(layout->tiles_per_row == 6);
            CHECK(layout->tiles_per_column == 6);
            CHECK(layout->tiles == 36);
            CHECK(layout->tiles >= smoke.depth);
            CHECK(layout->atlas_width == 192);
            CHECK(layout->atlas_height == 192);
            CHECK(layout->atlas_width <= 2048);
            CHECK(layout->atlas_height <= 2048);
        }

        // Deterministic tie-break: among equal minimax scores the smallest
        // area wins, then the smallest tiles_per_row. 1x1x6 at 100 gives
        // tx=2 (2x3, score (3, 6)) over tx=3 (3x2, score (3, 6)).
        const Gles2VolumeDescriptor strip{1,
            1,
            6,
            Gles2VolumeFilter::Nearest,
            std::array<Gles2VolumeWrap, 3>{
                Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
            false};
        const auto tie = plan_gles2_texture_atlas(strip, 100);
        CHECK(tie.has_value());
        if (tie) {
            CHECK(tie->tiles_per_row == 2);
            CHECK(tie->tiles_per_column == 3);
            CHECK(tie->atlas_width == 2);
            CHECK(tie->atlas_height == 3);
        }

        // Declines.
        Gles2VolumeDescriptor mipmapped = smoke;
        mipmapped.mipmapped = true;
        const auto declinedMip = plan_gles2_texture_atlas(mipmapped, 2048);
        CHECK(!declinedMip.has_value());
        CHECK(declinedMip.error().find("mipmapped") != std::string::npos);

        const auto tooWide = plan_gles2_texture_atlas(
            Gles2VolumeDescriptor{256,
                1,
                1,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{
                    Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
                false},
            64);
        CHECK(!tooWide.has_value());
        CHECK(tooWide.error().find("GL_MAX_TEXTURE_SIZE") != std::string::npos);

        // 2x2x256 at 16: any tiling needs at least 32 rows of height 2.
        const auto tooDeep = plan_gles2_texture_atlas(
            Gles2VolumeDescriptor{2,
                2,
                256,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{
                    Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
                false},
            16);
        CHECK(!tooDeep.has_value());
        CHECK(tooDeep.error().find("GL_MAX_TEXTURE_SIZE") != std::string::npos);

        const auto zero = plan_gles2_texture_atlas(
            Gles2VolumeDescriptor{0,
                1,
                1,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{
                    Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
                false},
            64);
        CHECK(!zero.has_value());
        CHECK(zero.error().find("non-zero") != std::string::npos);
    }

    void repack_tests() {
        // 2x3x3 at 100 tiles as 3 tiles in one row (6x3 atlas, no unused tile).
        const Gles2VolumeDescriptor small{2,
            3,
            3,
            Gles2VolumeFilter::Nearest,
            std::array<Gles2VolumeWrap, 3>{
                Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
            false};
        const auto layout = plan_gles2_texture_atlas(small, 100);
        CHECK(layout.has_value());
        if (!layout) return;
        CHECK(layout->tiles_per_row == 3);
        CHECK(layout->tiles_per_column == 1);

        std::vector<std::uint8_t> volume(2 * 3 * 3);
        for (std::uint32_t z = 0; z < 3; ++z)
            for (std::uint32_t y = 0; y < 3; ++y)
                for (std::uint32_t x = 0; x < 2; ++x)
                    volume[(z * 3 + y) * 2 + x] = static_cast<std::uint8_t>(z * 10 + y * 3 + x);
        std::vector<std::uint8_t> atlas(layout->atlas_width * layout->atlas_height, 0xA5);
        const auto repacked = repack_gles2_volume_r8(volume, 2, 3, 3, *layout, atlas);
        CHECK(repacked.has_value());
        bool mapping_holds = repacked.has_value();
        if (mapping_holds) {
            for (std::uint32_t z = 0; z < 3; ++z)
                for (std::uint32_t y = 0; y < 3; ++y)
                    for (std::uint32_t x = 0; x < 2; ++x) {
                        // Tile column z, row 0: pixel (z*2 + x, y).
                        const std::size_t pixel =
                            static_cast<std::size_t>(y) * layout->atlas_width + z * 2 + x;
                        if (atlas[pixel] != static_cast<std::uint8_t>(z * 10 + y * 3 + x))
                            mapping_holds = false;
                    }
        }
        CHECK(mapping_holds);

        // Unused tiles are zero-filled: 2x2x3 at 100 tiles 2 per row -> a 4x4
        // atlas with one tile past the depth.
        const auto sparse = plan_gles2_texture_atlas(
            Gles2VolumeDescriptor{2,
                2,
                3,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{
                    Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
                false},
            100);
        CHECK(sparse.has_value());
        if (sparse) {
            CHECK(sparse->tiles == 4);
            CHECK(sparse->atlas_width == 4);
            CHECK(sparse->atlas_height == 4);
            std::vector<std::uint8_t> volume(2 * 2 * 3, 0x7EU);
            std::vector<std::uint8_t> atlas(16, 0xA5);
            const auto repacked = repack_gles2_volume_r8(volume, 2, 2, 3, *sparse, atlas);
            CHECK(repacked.has_value());
            // Tile 3 (column 1, row 1) covers pixels x in [2, 4), y in [2, 4).
            bool unused_zero = repacked.has_value();
            for (std::uint32_t y = 2; y < 4; ++y)
                for (std::uint32_t x = 2; x < 4; ++x)
                    if (atlas[static_cast<std::size_t>(y) * 4 + x] != 0) unused_zero = false;
            CHECK(unused_zero);
            // Slice 0 lands at pixels (0..1, 0..1); slice 2 (tile column 0,
            // tile row 1) at (0..1, 2..3).
            CHECK(repacked.has_value() && atlas[0] == 0x7E);
            CHECK(repacked.has_value() && atlas[2 * 4 + 1] == 0x7E);
        }

        // Declines: byte-length, atlas-size and layout mismatches.
        std::vector<std::uint8_t> decline_volume(18, 0);
        std::vector<std::uint8_t> decline_atlas(18, 0);
        CHECK(repack_gles2_volume_r8(decline_volume, 2, 3, 3, *layout, decline_atlas).has_value());
        CHECK(!repack_gles2_volume_r8(decline_volume, 2, 3, 4, *layout, decline_atlas).has_value());
        std::vector<std::uint8_t> short_atlas(17, 0);
        CHECK(!repack_gles2_volume_r8(decline_volume, 2, 3, 3, *layout, short_atlas).has_value());
        Gles2TextureAtlasLayout mismatched = *layout;
        mismatched.atlas_width = 7;
        CHECK(!repack_gles2_volume_r8(decline_volume, 2, 3, 3, mismatched, decline_atlas)
                .has_value());
    }

    void shader_generation_tests() {
        const Gles2VolumeDescriptor smoke{32,
            32,
            32,
            Gles2VolumeFilter::Linear,
            std::array<Gles2VolumeWrap, 3>{
                Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat},
            false};
        const auto layout = plan_gles2_texture_atlas(smoke, 2048);
        CHECK(layout.has_value());
        if (!layout) return;

        const auto linear = generate_gles2_volume_sampler(smoke, *layout, "u-noise");
        CHECK(linear.has_value());
        if (linear) {
            CHECK(linear->sampler_name == "u_noise");
            CHECK(linear->function_name == "hypr_volume3_u_noise");
            CHECK(linear->uniforms.empty());
            CHECK(linear->call("p") == "hypr_volume3_u_noise(u_noise, p)");
            CHECK(linear->source.find("sampler2D atlas") != std::string::npos);
            CHECK(linear->source.find("32.0") != std::string::npos);
            CHECK(linear->source.find("192.0") != std::string::npos);
            CHECK(linear->source.find("mod(coord.x, 1.0)") != std::string::npos);
            CHECK(count_occurrences(linear->source, "texture2D(") == 8);
            CHECK(linear->source.find("mix(") != std::string::npos);
        }

        Gles2VolumeDescriptor nearest = smoke;
        nearest.filter = Gles2VolumeFilter::Nearest;
        const auto nearestRewrite = generate_gles2_volume_sampler(nearest, *layout, "u_noise");
        CHECK(nearestRewrite.has_value());
        if (nearestRewrite) {
            CHECK(count_occurrences(nearestRewrite->source, "texture2D(") == 1);
            CHECK(nearestRewrite->source.find("mix(") == std::string::npos);
        }

        const auto clamped = generate_gles2_volume_sampler(
            Gles2VolumeDescriptor{32,
                32,
                32,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{Gles2VolumeWrap::ClampToEdge,
                    Gles2VolumeWrap::ClampToEdge,
                    Gles2VolumeWrap::ClampToEdge},
                false},
            *layout,
            "u_noise");
        CHECK(clamped.has_value());
        CHECK(clamped->source.find("clamp(coord.x, 0.0, 1.0)") != std::string::npos);

        const auto mirrored = generate_gles2_volume_sampler(
            Gles2VolumeDescriptor{32,
                32,
                32,
                Gles2VolumeFilter::Nearest,
                std::array<Gles2VolumeWrap, 3>{Gles2VolumeWrap::MirroredRepeat,
                    Gles2VolumeWrap::MirroredRepeat,
                    Gles2VolumeWrap::MirroredRepeat},
                false},
            *layout,
            "u_noise");
        CHECK(mirrored.has_value());
        CHECK(mirrored->source.find("mod(coord.z, 2.0)") != std::string::npos);

        // Declines: mipmapped, zero dimensions, layout mismatch.
        Gles2VolumeDescriptor mipmapped = smoke;
        mipmapped.mipmapped = true;
        CHECK(!generate_gles2_volume_sampler(mipmapped, *layout, "u_noise").has_value());
        CHECK(!generate_gles2_volume_sampler(Gles2VolumeDescriptor{0, 32, 32}, *layout, "u_noise")
                .has_value());
        Gles2TextureAtlasLayout mismatched = *layout;
        mismatched.atlas_width = 200;
        CHECK(!generate_gles2_volume_sampler(smoke, mismatched, "u_noise").has_value());
    }
    // ---- Real-context infrastructure ----

    struct Context {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;
    };

    [[nodiscard]] Context create_context(EGLDisplay display, EGLSurface surface, bool es3) {
        Context ctx;
        ctx.display = display;
        ctx.surface = surface;
        const EGLint renderable = es3 ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_ES2_BIT;
        const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
            EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE,
            renderable,
            EGL_RED_SIZE,
            8,
            EGL_GREEN_SIZE,
            8,
            EGL_BLUE_SIZE,
            8,
            EGL_ALPHA_SIZE,
            8,
            EGL_NONE};
        EGLConfig config{};
        EGLint config_count = 0;
        if (eglChooseConfig(display, configAttributes, &config, 1, &config_count) == EGL_FALSE ||
            config_count != 1)
            return ctx;
        const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, es3 ? 3 : 2, EGL_NONE};
        ctx.context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
        if (ctx.context == EGL_NO_CONTEXT ||
            eglMakeCurrent(display, surface, surface, ctx.context) == EGL_FALSE)
            return ctx;
        ctx.valid = true;
        return ctx;
    }

    [[nodiscard]] std::string gl_version_string() {
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        return version != nullptr ? std::string(version) : std::string("<none>");
    }

    // Both dialects share the grid decomposition: pixel (x, y) samples
    // grid[y * 64 + x] decomposed base-16 into (gx, gy, gz).
    constexpr const char *K_ES2_VERTEX = R"GLSL(
attribute vec2 a_position;
void main() {
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)GLSL";
    constexpr const char *K_ES3_VERTEX = R"GLSL(
#version 300 es
in vec2 a_position;
void main() {
    gl_Position = vec4(a_position, 0.0, 1.0);
}
)GLSL";

    [[nodiscard]] std::string es2_grid_function() {
        // Maps the integer grid index (passed as a float) to K_GRID[index].
        std::string source = "float hypr_grid(float i) {\n    return ";
        for (std::size_t index = 0; index < 16; ++index) {
            source += "i == " + std::to_string(index) + ".0 ? ";
            source += K_GRID_TEXT[index];
            source += index == 15 ? " : 0.0;\n" : " : ";
        }
        source += "}\n";
        return source;
    }

    [[nodiscard]] std::string es2_fragment_source(const std::string &helper) {
        std::string source = "precision highp float;\nuniform sampler2D u_noise;\n";
        source += helper;
        source += es2_grid_function();
        source += "void main() {\n";
        source += "    int idx = int(gl_FragCoord.y) * " + std::to_string(K_GRID_SIDE) +
                  " + int(gl_FragCoord.x);\n";
        source += R"GLSL(    int a = idx / 16;
    int b = idx - a * 16;
    int c = a / 16;
    int d = a - c * 16;
    vec3 p = vec3(hypr_grid(float(b)), hypr_grid(float(d)), hypr_grid(float(c)));
    float v = hypr_volume3_u_noise(u_noise, p);
    gl_FragColor = vec4(v, v, v, 1.0);
}
)GLSL";
        return source;
    }

    [[nodiscard]] std::string es3_fragment_source() {
        std::string source =
            "#version 300 es\nprecision highp float;\nprecision highp sampler3D;\nuniform "
            "sampler3D u_noise;\nout vec4 frag_color;\nconst float GRID[16] = float[16](\n";
        for (std::size_t index = 0; index < 16; ++index) {
            source += "    ";
            source += K_GRID_TEXT[index];
            source += index == 15 ? ");\n" : ",\n";
        }
        source += R"GLSL(
void main() {
    int idx = int(gl_FragCoord.y) * 64 + int(gl_FragCoord.x);
    vec3 p = vec3(GRID[idx % 16], GRID[(idx / 16) % 16], GRID[idx / 256]);
    float v = texture(u_noise, p).r;
    frag_color = vec4(v, v, v, 1.0);
}
)GLSL";
        return source;
    }

    struct ModeSet {
        std::array<Gles2VolumeWrap, 3> wrap;
        const char *name;
    };
    constexpr ModeSet K_MODE_SETS[4] = {
        {{Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat}, "repeat"},
        {{Gles2VolumeWrap::ClampToEdge, Gles2VolumeWrap::ClampToEdge, Gles2VolumeWrap::ClampToEdge},
            "clamp"},
        {{Gles2VolumeWrap::MirroredRepeat,
             Gles2VolumeWrap::MirroredRepeat,
             Gles2VolumeWrap::MirroredRepeat},
            "mirrored"},
        {{Gles2VolumeWrap::Repeat, Gles2VolumeWrap::ClampToEdge, Gles2VolumeWrap::MirroredRepeat},
            "mixed"},
    };

    [[nodiscard]] GLenum hardware_wrap(Gles2VolumeWrap mode) {
        switch (mode) {
            case Gles2VolumeWrap::Repeat:
                return GL_REPEAT;
            case Gles2VolumeWrap::ClampToEdge:
                return GL_CLAMP_TO_EDGE;
            case Gles2VolumeWrap::MirroredRepeat:
                return GL_MIRRORED_REPEAT;
        }
        return GL_REPEAT;
    }

    struct QuadBuffer {
        GLuint name = 0;
        QuadBuffer() {
            glGenBuffers(1, &name);
            const std::array<float, 8> quad{-1.0F, -1.0F, 1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F};
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glBufferData(GL_ARRAY_BUFFER, quad.size() * sizeof(float), quad.data(), GL_STATIC_DRAW);
        }
        ~QuadBuffer() {
            if (name) glDeleteBuffers(1, &name);
        }
    };

    // Draws the 64x64 grid into the pbuffer default framebuffer and reads it
    // back; the texture bound on the sampler unit is whatever the program's
    // u_noise resolves to.
    void sample_grid(GLuint program, const QuadBuffer &quad, std::vector<std::uint8_t> &pixels) {
        pixels.assign(static_cast<std::size_t>(K_GRID_SIDE) * K_GRID_SIDE * 4, 0);
        glViewport(0, 0, K_GRID_SIDE, K_GRID_SIDE);
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(program);
        glBindBuffer(GL_ARRAY_BUFFER, quad.name);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glReadPixels(0, 0, K_GRID_SIDE, K_GRID_SIDE, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        require_gl("grid sampling");
    }

    void report_mismatch(const char *what,
        const char *mode_name,
        const char *filter_name,
        int worst,
        int bound,
        int worst_idx) {
        std::fprintf(stderr,
            "%s %s/%s: worst diff %d > bound %d at grid index %d (coord %.4f, %.4f, %.4f)\n",
            what,
            mode_name,
            filter_name,
            worst,
            bound,
            worst_idx,
            worst_idx >= 0 ? K_GRID[worst_idx % 16] : 0.0F,
            worst_idx >= 0 ? K_GRID[(worst_idx / 16) % 16] : 0.0F,
            worst_idx >= 0 ? K_GRID[worst_idx / 256] : 0.0F);
    }

    void check_atlas_pixels(const std::vector<std::uint8_t> &volume,
        const Gles2VolumeDescriptor &descriptor,
        const std::vector<std::uint8_t> &pixels,
        const char *mode_name,
        const char *filter_name) {
        const int bound = descriptor.filter == Gles2VolumeFilter::Nearest ? 0 : 1;
        int worst = 0;
        int worst_idx = -1;
        for (int idx = 0; idx < K_GRID_SIDE * K_GRID_SIDE && idx < 16 * 16 * 16; ++idx) {
            const std::uint8_t expected = reference_sample(
                volume, descriptor, K_GRID[idx % 16], K_GRID[(idx / 16) % 16], K_GRID[idx / 256]);
            const std::uint8_t got = pixels[static_cast<std::size_t>(idx) * 4];
            const int diff = std::abs(static_cast<int>(got) - static_cast<int>(expected));
            if (diff > worst) {
                worst = diff;
                worst_idx = idx;
            }
        }
        if (worst > bound)
            report_mismatch("atlas vs reference", mode_name, filter_name, worst, bound, worst_idx);
        CHECK(worst <= bound);
    }

    void check_hardware_pixels(const std::vector<std::uint8_t> &hardware,
        const std::vector<std::uint8_t> &atlas,
        const Gles2VolumeDescriptor &descriptor,
        const char *mode_name,
        const char *filter_name) {
        const int bound = descriptor.filter == Gles2VolumeFilter::Nearest ? 0 : 1;
        int worst = 0;
        int worst_idx = -1;
        for (int idx = 0; idx < K_GRID_SIDE * K_GRID_SIDE && idx < 16 * 16 * 16; ++idx) {
            const std::uint8_t hardwareByte = hardware[static_cast<std::size_t>(idx) * 4];
            const std::uint8_t atlasByte = atlas[static_cast<std::size_t>(idx) * 4];
            const int diff = std::abs(static_cast<int>(hardwareByte) - static_cast<int>(atlasByte));
            if (diff > worst) {
                worst = diff;
                worst_idx = idx;
            }
        }
        if (worst > bound)
            report_mismatch("hardware vs atlas", mode_name, filter_name, worst, bound, worst_idx);
        CHECK(worst <= bound);
    }
    // ---- Real ES 2.0 context: atlas helper vs CPU reference ----

    int run_atlas_es2() {
        EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY) return 77;
        EGLint major = 0, minor = 0;
        if (eglInitialize(display, &major, &minor) == EGL_FALSE) return 77;
        if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) return 77;
        const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
            EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE,
            EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE,
            8,
            EGL_GREEN_SIZE,
            8,
            EGL_BLUE_SIZE,
            8,
            EGL_ALPHA_SIZE,
            8,
            EGL_NONE};
        EGLConfig config{};
        EGLint config_count = 0;
        if (eglChooseConfig(display, configAttributes, &config, 1, &config_count) == EGL_FALSE ||
            config_count != 1)
            return 77;
        const EGLint surfaceAttributes[] = {
            EGL_WIDTH, K_GRID_SIDE, EGL_HEIGHT, K_GRID_SIDE, EGL_NONE};
        const EGLSurface surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
        if (surface == EGL_NO_SURFACE) return 77;
        const Context es2 = create_context(display, surface, false);
        if (!es2.valid) return 77;
        const std::string version = gl_version_string();
        std::printf("GL_VERSION: %s\n", version.c_str());
        if (!version.starts_with("OpenGL ES 2.")) return 77;

        GLint max_texture_size = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
        CHECK(max_texture_size >= static_cast<GLint>(K_VOLUME_SIZE));
        const auto volume = make_volume();
        const QuadBuffer quad;

        // Upload restores every piece of GL state it touches.
        {
            const auto layout = plan_gles2_texture_atlas(
                make_descriptor(Gles2VolumeFilter::Linear, K_MODE_SETS[0].wrap), max_texture_size);
            CHECK(layout.has_value());
            if (layout) {
                std::vector<std::uint8_t> atlas(
                    static_cast<std::size_t>(layout->atlas_width) * layout->atlas_height);
                CHECK(repack_gles2_volume_r8(
                    volume, K_VOLUME_SIZE, K_VOLUME_SIZE, K_VOLUME_SIZE, *layout, atlas)
                        .has_value());
                GLuint marker0 = 0, marker3 = 0;
                glGenTextures(1, &marker0);
                glGenTextures(1, &marker3);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, marker0);
                glActiveTexture(GL_TEXTURE0 + 3);
                glBindTexture(GL_TEXTURE_2D, marker3);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glActiveTexture(GL_TEXTURE0);
                const auto texture = upload_gles2_texture_atlas(3, *layout, atlas);
                CHECK(texture.has_value() && *texture != 0);
                GLint active = 0;
                glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
                CHECK(active == GL_TEXTURE0);
                GLint alignment = 0;
                glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
                CHECK(alignment == 4);
                GLint bound = 0;
                glActiveTexture(GL_TEXTURE0);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
                CHECK(static_cast<GLuint>(bound) == marker0);
                glActiveTexture(GL_TEXTURE0 + 3);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
                CHECK(static_cast<GLuint>(bound) == marker3);
                glActiveTexture(GL_TEXTURE0);
                require_gl("atlas upload state restoration");
                const GLuint textures[3] = {marker0, marker3, texture.has_value() ? *texture : 0};
                glDeleteTextures(3, textures);
            }
        }

        // Helper vs CPU reference over every wrap set and both filters.
        for (const ModeSet &modes : K_MODE_SETS) {
            for (const Gles2VolumeFilter filter :
                {Gles2VolumeFilter::Nearest, Gles2VolumeFilter::Linear}) {
                const auto descriptor = make_descriptor(filter, modes.wrap);
                const auto layout = plan_gles2_texture_atlas(descriptor, max_texture_size);
                CHECK(layout.has_value());
                if (!layout) continue;
                std::vector<std::uint8_t> atlas(
                    static_cast<std::size_t>(layout->atlas_width) * layout->atlas_height);
                CHECK(repack_gles2_volume_r8(
                    volume, K_VOLUME_SIZE, K_VOLUME_SIZE, K_VOLUME_SIZE, *layout, atlas)
                        .has_value());
                const auto texture = upload_gles2_texture_atlas(0, *layout, atlas);
                CHECK(texture.has_value() && *texture != 0);
                if (!texture) continue;
                const auto rewrite = generate_gles2_volume_sampler(descriptor, *layout, "u_noise");
                CHECK(rewrite.has_value());
                if (!rewrite) {
                    glDeleteTextures(1, &*texture);
                    continue;
                }
                const GLuint program = build_program(
                    K_ES2_VERTEX, es2_fragment_source(rewrite->source), {"a_position"});
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, *texture);
                std::vector<std::uint8_t> pixels;
                sample_grid(program, quad, pixels);
                check_atlas_pixels(volume,
                    descriptor,
                    pixels,
                    modes.name,
                    filter == Gles2VolumeFilter::Nearest ? "nearest" : "linear");
                glDeleteProgram(program);
                glDeleteTextures(1, &*texture);
            }
        }
        return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    // ---- Real ES 3.0 + ES 2.0 contexts: hardware vs atlas helper ----

    int run_compare() {
        const auto volume = make_volume();
        std::vector<std::vector<std::uint8_t>> hardware(
            std::size(K_MODE_SETS) * 2);  // [mode set][filter]

        // Phase 1: hardware texture(sampler3D, p) on a real ES 3.0 context.
        {
            EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY) return 77;
            EGLint major = 0, minor = 0;
            if (eglInitialize(display, &major, &minor) == EGL_FALSE) return 77;
            if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) return 77;
            const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
                EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE,
                EGL_OPENGL_ES3_BIT,
                EGL_RED_SIZE,
                8,
                EGL_GREEN_SIZE,
                8,
                EGL_BLUE_SIZE,
                8,
                EGL_ALPHA_SIZE,
                8,
                EGL_NONE};
            EGLConfig config{};
            EGLint config_count = 0;
            if (eglChooseConfig(display, configAttributes, &config, 1, &config_count) ==
                    EGL_FALSE ||
                config_count != 1)
                return 77;
            const EGLint surfaceAttributes[] = {
                EGL_WIDTH, K_GRID_SIDE, EGL_HEIGHT, K_GRID_SIDE, EGL_NONE};
            const EGLSurface surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            if (surface == EGL_NO_SURFACE) return 77;
            const Context es3 = create_context(display, surface, true);
            if (!es3.valid) return 77;
            const std::string version = gl_version_string();
            std::printf("GL_VERSION: %s\n", version.c_str());
            if (!version.starts_with("OpenGL ES 3.")) return 77;

            const QuadBuffer quad;
            for (std::size_t mode_index = 0; mode_index < std::size(K_MODE_SETS); ++mode_index) {
                const ModeSet &modes = K_MODE_SETS[mode_index];
                for (const Gles2VolumeFilter filter :
                    {Gles2VolumeFilter::Nearest, Gles2VolumeFilter::Linear}) {
                    const std::size_t slot =
                        mode_index * 2 + (filter == Gles2VolumeFilter::Linear ? 1 : 0);
                    GLuint texture = 0;
                    glGenTextures(1, &texture);
                    glBindTexture(GL_TEXTURE_3D, texture);
                    glTexImage3D(GL_TEXTURE_3D,
                        0,
                        GL_R8,
                        K_VOLUME_SIZE,
                        K_VOLUME_SIZE,
                        K_VOLUME_SIZE,
                        0,
                        GL_RED,
                        GL_UNSIGNED_BYTE,
                        volume.data());
                    const GLint filtering =
                        filter == Gles2VolumeFilter::Nearest ? GL_NEAREST : GL_LINEAR;
                    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, filtering);
                    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, filtering);
                    for (const GLenum axis :
                        {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R})
                        glTexParameteri(GL_TEXTURE_3D,
                            axis,
                            hardware_wrap(modes.wrap[axis == GL_TEXTURE_WRAP_S   ? 0
                                                     : axis == GL_TEXTURE_WRAP_T ? 1
                                                                                 : 2]));
                    const GLuint program =
                        build_program(K_ES3_VERTEX, es3_fragment_source(), {"a_position"});
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_3D, texture);
                    sample_grid(program, quad, hardware[slot]);
                    glDeleteProgram(program);
                    glDeleteTextures(1, &texture);
                }
            }
        }

        // Phase 2: the atlas helper on a real ES 2.0 context, same grid.
        {
            EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY) return 77;
            EGLint major = 0, minor = 0;
            if (eglInitialize(display, &major, &minor) == EGL_FALSE) return 77;
            if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) return 77;
            const EGLint configAttributes[] = {EGL_SURFACE_TYPE,
                EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE,
                EGL_OPENGL_ES2_BIT,
                EGL_RED_SIZE,
                8,
                EGL_GREEN_SIZE,
                8,
                EGL_BLUE_SIZE,
                8,
                EGL_ALPHA_SIZE,
                8,
                EGL_NONE};
            EGLConfig config{};
            EGLint config_count = 0;
            if (eglChooseConfig(display, configAttributes, &config, 1, &config_count) ==
                    EGL_FALSE ||
                config_count != 1)
                return 77;
            const EGLint surfaceAttributes[] = {
                EGL_WIDTH, K_GRID_SIDE, EGL_HEIGHT, K_GRID_SIDE, EGL_NONE};
            const EGLSurface surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            if (surface == EGL_NO_SURFACE) return 77;
            const Context es2 = create_context(display, surface, false);
            if (!es2.valid) return 77;
            const std::string version = gl_version_string();
            std::printf("GL_VERSION: %s\n", version.c_str());
            // The helper is ESSL 1.00 source, valid on any ES >= 2.0 context;
            // MESA_GLES_VERSION_OVERRIDE=3.0 makes even a client-version-2
            // request report 3.0. The strict ES 2.0 context requirement is
            // covered by --atlas-es2.
            if (!version.starts_with("OpenGL ES 2.") && !version.starts_with("OpenGL ES 3."))
                return 77;

            GLint max_texture_size = 0;
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
            const QuadBuffer quad;
            for (std::size_t mode_index = 0; mode_index < std::size(K_MODE_SETS); ++mode_index) {
                const ModeSet &modes = K_MODE_SETS[mode_index];
                for (const Gles2VolumeFilter filter :
                    {Gles2VolumeFilter::Nearest, Gles2VolumeFilter::Linear}) {
                    const std::size_t slot =
                        mode_index * 2 + (filter == Gles2VolumeFilter::Linear ? 1 : 0);
                    const auto descriptor = make_descriptor(filter, modes.wrap);
                    const auto layout = plan_gles2_texture_atlas(descriptor, max_texture_size);
                    CHECK(layout.has_value());
                    if (!layout) continue;
                    std::vector<std::uint8_t> atlas(
                        static_cast<std::size_t>(layout->atlas_width) * layout->atlas_height);
                    CHECK(repack_gles2_volume_r8(
                        volume, K_VOLUME_SIZE, K_VOLUME_SIZE, K_VOLUME_SIZE, *layout, atlas)
                            .has_value());
                    const auto texture = upload_gles2_texture_atlas(0, *layout, atlas);
                    CHECK(texture.has_value() && *texture != 0);
                    if (!texture) continue;
                    const auto rewrite =
                        generate_gles2_volume_sampler(descriptor, *layout, "u_noise");
                    CHECK(rewrite.has_value());
                    if (!rewrite) {
                        glDeleteTextures(1, &*texture);
                        continue;
                    }
                    const GLuint program = build_program(
                        K_ES2_VERTEX, es2_fragment_source(rewrite->source), {"a_position"});
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, *texture);
                    std::vector<std::uint8_t> pixels;
                    sample_grid(program, quad, pixels);
                    check_hardware_pixels(hardware[slot],
                        pixels,
                        descriptor,
                        modes.name,
                        filter == Gles2VolumeFilter::Nearest ? "nearest" : "linear");
                    glDeleteProgram(program);
                    glDeleteTextures(1, &*texture);
                }
            }
        }
        return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
}  // namespace

int main(int argc, char *const *argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    try {
        if (mode.empty()) {
            plan_tests();
            repack_tests();
            shader_generation_tests();
            return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
        }
        if (mode == "--atlas-es2") return run_atlas_es2();
        if (mode == "--compare") return run_compare();
        std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
        return 2;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    }
}

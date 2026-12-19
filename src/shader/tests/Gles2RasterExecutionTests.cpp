// Runtime execution tests for the GLES 2.0 direct raster path (P3 Phase
// C2/C3). The fragment shader under test is the real representative Fade
// effect (effects/fade): raster_sources emits its authored ESSL 300 es pair,
// the production sidecar loader (Gles2SidecarLoader::translate_sources, ABI
// v2) translates it to the ESSL 1.00 pair the executor consumes, and the
// host-facing draw boundary is the runtime's Frame / Source / Target / Values
// contracts. Rendering is proven by pixels, never by source text. The test
// takes the sidecar library path as argv[2]; without a loadable sidecar it
// skips (77) like every other unavailable-capability report.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "Check.hpp"
#include "gl/Gles2Capabilities.hpp"
#include "shader/Gles2RasterExecution.hpp"
#include "shader/Gles2SidecarLoader.hpp"
#include "shader/Package.hpp"

namespace {
    using namespace hyprimate::shader;
    using hyprimate::gl::Gles2Capabilities;
    constexpr unsigned WIDTH = 4, HEIGHT = 4;
    constexpr std::size_t PIXELS = WIDTH * HEIGHT;
    constexpr std::size_t PIXEL_BYTES = PIXELS * 4;

    void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    // ---- declines before any GL call (no context exists in this section) ----

    Gles2Capabilities fake_caps() noexcept {
        Gles2Capabilities caps;
        caps.is_es = true;
        caps.major_version = 2;
        caps.fragment_highp_float = true;
        caps.gles2_admitted = true;
        return caps;
    }

    Gles2SidecarBinding mk_attr(std::string name, std::uint32_t location) noexcept {
        Gles2SidecarBinding binding;
        binding.kind = Gles2SidecarBindingKind::Attribute;
        binding.name = std::move(name);
        binding.location = location;
        binding.scalar_type = HYPRIMATE_GLES2_SCALAR_FLOAT;
        binding.components = 1;
        return binding;
    }

    Gles2SidecarBinding mk_uniform(std::string name,
        std::int32_t scalar_type,
        std::int32_t role,
        std::uint32_t components = 1) noexcept {
        Gles2SidecarBinding binding;
        binding.kind = Gles2SidecarBindingKind::Uniform;
        binding.name = std::move(name);
        binding.scalar_type = scalar_type;
        binding.role = role;
        binding.components = components;
        return binding;
    }

    Gles2SidecarBinding mk_sampler(std::string name, std::string source = {}) noexcept {
        Gles2SidecarBinding binding;
        binding.kind = Gles2SidecarBindingKind::Sampler;
        binding.name = std::move(name);
        binding.source = std::move(source);
        return binding;
    }

    Gles2SidecarOutcome fake_outcome(std::vector<Gles2SidecarBinding> bindings) {
        Gles2SidecarOutcome outcome;
        outcome.status = Gles2SidecarStatus::Admitted;
        outcome.source = "#version 100\nvoid main() {}\n";
        outcome.bindings = std::move(bindings);
        return outcome;
    }

    Gles2SidecarOutcome fake_vertex() {
        return fake_outcome({mk_attr("a_vertex_id", 0)});
    }

    Package fade_like_package() {
        Package package;
        Parameter tint;
        tint.name = "tint";
        tint.initial = {ValueType::Vec3, {1, 1, 1, 0}, 0};
        package.parameters.push_back(tint);
        return package;
    }

    Pass fade_like_pass() {
        Pass pass;
        pass.name = "render";
        return pass;
    }

    void declines_before_gl() {
        const Gles2SidecarOutcome fragment = fake_outcome({});
        const Package package = fade_like_package();

        auto vertex = fake_vertex();
        auto caps = fake_caps();
        caps.is_es = false;
        CHECK(!Gles2RasterPass::prepare(caps, package, fade_like_pass(), vertex, fragment));

        caps = fake_caps();
        caps.fragment_highp_float = false;
        CHECK(Gles2RasterPass::prepare(caps, package, fade_like_pass(), vertex, fragment)
                  .error()
                  .find("highp") != std::string::npos);

        auto declined = fake_outcome({mk_attr("a_vertex_id", 0)});
        declined.status = Gles2SidecarStatus::Declined;
        declined.reason = "sidecar declined";
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), declined, fragment)
                  .error()
                  .find("sidecar-admitted") != std::string::npos);

        auto pass = fade_like_pass();
        pass.compute = true;
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("compute") != std::string::npos);

        pass = fade_like_pass();
        pass.transform_feedback = true;
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("transform feedback") != std::string::npos);

        pass = fade_like_pass();
        pass.kernel = "kernel";
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("CPU-driven") != std::string::npos);

        pass = fade_like_pass();
        pass.cpu = "cpu";
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("CPU-driven") != std::string::npos);

        pass = fade_like_pass();
        pass.cpu_parameters.push_back(0);
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("CPU-driven") != std::string::npos);

        pass = fade_like_pass();
        pass.blocks.push_back({"block", {}});
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("uniform blocks") != std::string::npos);

        pass = fade_like_pass();
        pass.workspace_items = WorkspaceItems::Previews;
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("workspace item") != std::string::npos);

        pass = fade_like_pass();
        pass.mesh = 0;
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, pass, vertex, fragment)
                  .error()
                  .find("mesh") != std::string::npos);

        auto extended = fake_outcome({});
        extended.required_extensions.push_back("GL_OES_standard_derivatives");
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), vertex, extended)
                  .error()
                  .find("GL_OES_standard_derivatives") != std::string::npos);

        extended = fake_outcome({});
        extended.required_extensions.push_back("GL_OES_unknown_extension");
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), vertex, extended)
                  .error()
                  .find("GL_OES_unknown_extension") != std::string::npos);

        auto missing_id = fake_outcome({});
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), missing_id, fragment)
                  .error()
                  .find("default quad contract") != std::string::npos);

        auto other_id = fake_outcome({mk_attr("a_position", 0)});
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), other_id, fragment)
                  .error()
                  .find("a_position") != std::string::npos);

        auto with_fragment_attribute = fake_outcome({mk_attr("a_position", 0)});
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), vertex, with_fragment_attribute)
                  .error()
                  .find("must not reflect vertex attributes") != std::string::npos);

        auto with_array = fake_vertex();
        with_array.bindings.push_back(
            mk_uniform("u_array", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN));
        with_array.bindings.back().array_size = 2;
        CHECK(Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), with_array, fragment)
                  .error()
                  .find("uniform arrays") != std::string::npos);

        auto with_uint_vector = fake_vertex();
        with_uint_vector.bindings.push_back(mk_uniform("u_uint",
            HYPRIMATE_GLES2_SCALAR_UNSIGNED_INTEGER,
            HYPRIMATE_GLES2_ROLE_LOWERED_UINT32,
            2));
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_uint_vector, fragment)
                  .error()
                  .find("uint32 vector") != std::string::npos);

        auto with_unknown = fake_vertex();
        with_unknown.bindings.push_back(
            mk_uniform("u_unknown", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN));
        CHECK(
            Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), with_unknown, fragment)
                .error()
                .find("neither a served builtin nor a package parameter") != std::string::npos);

        auto with_bad_builtin_type = fake_vertex();
        with_bad_builtin_type.bindings.push_back(mk_uniform(
            "hypr_progress", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN, 2));
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_bad_builtin_type, fragment)
                  .error()
                  .find("does not match the builtin uniform type") != std::string::npos);

        auto with_matrix_builtin = fake_vertex();
        with_matrix_builtin.bindings.push_back(mk_uniform(
            "hypr_source_uv", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN, 4));
        with_matrix_builtin.bindings.back().columns = 4;
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_matrix_builtin, fragment)
                  .error()
                  .find("does not match the builtin uniform type") != std::string::npos);

        Package vec4_package = package;
        Parameter vec4_param;
        vec4_param.name = "u_vec4_param";
        vec4_param.initial = {ValueType::Vec4, {1, 0, 0, 1}, 0};
        vec4_package.parameters.push_back(vec4_param);
        auto with_matrix_param = fake_vertex();
        with_matrix_param.bindings.push_back(mk_uniform(
            "u_vec4_param", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN, 4));
        with_matrix_param.bindings.back().columns = 4;
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), vec4_package, fade_like_pass(), with_matrix_param, fragment)
                  .error()
                  .find("does not match the package parameter type") != std::string::npos);

        auto with_orphan_texsize = fake_vertex();
        with_orphan_texsize.bindings.push_back(mk_uniform("hypr_texsize_hypr_source",
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE,
            2));
        with_orphan_texsize.bindings.back().source = "hypr_source";
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_orphan_texsize, fragment)
                  .error()
                  .find("names no reflected sampler") != std::string::npos);

        auto with_destination_texsize = fake_vertex();
        with_destination_texsize.bindings.push_back(mk_sampler("hypr_destination"));
        with_destination_texsize.bindings.push_back(mk_uniform("hypr_texsize_hypr_destination",
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE,
            2));
        with_destination_texsize.bindings.back().source = "hypr_destination";
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_destination_texsize, fragment)
                  .error()
                  .find("needs a 2D input with a known extent") != std::string::npos);

        auto with_odd_sampler = fake_vertex();
        with_odd_sampler.bindings.push_back(mk_sampler("a_other_sampler"));
        CHECK(Gles2RasterPass::prepare(
                  fake_caps(), package, fade_like_pass(), with_odd_sampler, fragment)
                  .error()
                  .find("unsupported GLES 2.0 sampler") != std::string::npos);
    }

    // Packed field bindings decline by name before any GL call: a reflected hc_tex_<alias> with no
    // sampled view, and a generated hc_size_<alias> or hypr_texsize_<alias> uniform whose reflected
    // type is not the served arity.
    void declines_packed_field_bindings() {
        const auto vertex = fake_vertex();
        const Package package = fade_like_package();
        const std::array<SampledFieldView, 1> views{
            SampledFieldView{"hc_tex_x", 1, {4, 4}, {4, 4}, 1}};
        Pass field_pass = fade_like_pass();
        field_pass.inputs.push_back({"x", {ResourceKind::Field, 0}});

        {
            const auto r = Gles2RasterPass::prepare(fake_caps(),
                package,
                fade_like_pass(),
                vertex,
                fake_outcome({mk_sampler("hc_tex_x")}));
            CHECK(!r &&
                  r.error().find("unsupported GLES 2.0 sampler: hc_tex_x") != std::string::npos);
        }
        {
            const auto r = Gles2RasterPass::prepare(fake_caps(),
                package,
                field_pass,
                vertex,
                fake_outcome({mk_sampler("hc_tex_x"),
                    mk_uniform(
                        "hc_size_x", HYPRIMATE_GLES2_SCALAR_FLOAT, HYPRIMATE_GLES2_ROLE_PLAIN, 3)}),
                {},
                views);
            CHECK(
                !r && r.error().find("hc_size_x has reflected type float x 3, expected int x 3") !=
                          std::string::npos);
        }
        {
            const auto r = Gles2RasterPass::prepare(fake_caps(),
                package,
                field_pass,
                vertex,
                fake_outcome({mk_sampler("hc_tex_x"),
                    mk_uniform("hc_size_x",
                        HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                        HYPRIMATE_GLES2_ROLE_PLAIN,
                        2)}),
                {},
                views);
            CHECK(!r && r.error().find("hc_size_x has reflected type int x 2, expected int x 3") !=
                            std::string::npos);
        }
        {
            auto outcome = fake_outcome({mk_sampler("hc_tex_x")});
            outcome.bindings.push_back(mk_uniform("hypr_texsize_hc_tex_x",
                HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE,
                2));
            outcome.bindings.back().source = "hc_tex_x";
            const auto r = Gles2RasterPass::prepare(
                fake_caps(), package, field_pass, vertex, outcome, {}, views);
            CHECK(
                !r && r.error().find(
                          "hypr_texsize_hc_tex_x has reflected type int x 2, expected float x 2") !=
                          std::string::npos);
        }
        {
            auto outcome = fake_outcome({mk_sampler("hypr_source")});
            outcome.bindings.push_back(mk_uniform("hypr_texsize_hypr_source",
                HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE,
                2));
            outcome.bindings.back().source = "hypr_source";
            const auto r =
                Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), vertex, outcome);
            CHECK(!r &&
                  r.error().find(
                      "hypr_texsize_hypr_source has reflected type int x 2, expected float x 2") !=
                      std::string::npos);
        }
        {
            auto outcome = fake_outcome({mk_sampler("hypr_source")});
            outcome.bindings.push_back(mk_uniform("hypr_texsize_hypr_source",
                HYPRIMATE_GLES2_SCALAR_FLOAT,
                HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE,
                3));
            outcome.bindings.back().source = "hypr_source";
            const auto r =
                Gles2RasterPass::prepare(fake_caps(), package, fade_like_pass(), vertex, outcome);
            CHECK(
                !r &&
                r.error().find(
                    "hypr_texsize_hypr_source has reflected type float x 3, expected float x 2") !=
                    std::string::npos);
        }
    }

    // ---- the real Fade pair through the production sidecar loader ----

    struct EglContext {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLSurface surface = EGL_NO_SURFACE;
        EGLContext context = EGL_NO_CONTEXT;
        bool valid = false;

        explicit EglContext(EGLint version) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            EGLint major = 0, minor = 0;
            if (display == EGL_NO_DISPLAY || eglInitialize(display, &major, &minor) == EGL_FALSE ||
                eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE)
                return;
            const EGLint config_attributes[] = {EGL_SURFACE_TYPE,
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
            EGLint count = 0;
            if (eglChooseConfig(display, config_attributes, &config, 1, &count) == EGL_FALSE ||
                count != 1)
                return;
            const EGLint surface_attributes[] = {EGL_WIDTH,
                static_cast<EGLint>(WIDTH),
                EGL_HEIGHT,
                static_cast<EGLint>(HEIGHT),
                EGL_NONE};
            const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surface_attributes);
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
            valid = surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                    eglMakeCurrent(display, surface, surface, context) != EGL_FALSE;
        }

        ~EglContext() {
            if (display == EGL_NO_DISPLAY) return;
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
            if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
            eglTerminate(display);
        }
    };

    // ---- caller state the executor must restore exactly ----

    struct CallerSnapshot {
        GLint program = 0;
        GLint active_texture = 0;
        std::array<GLint, 2> textures{};
        GLint buffer_binding = 0;
        bool culling = false;
        bool blending = false;
        GLint blend_source = 0, blend_destination = 0, blend_source_alpha = 0;
        GLint blend_destination_alpha = 0, blend_equation_rgb = 0, blend_equation_alpha = 0;
        GLint viewport[4] = {}, scissor[4] = {};
        bool scissor_enabled = false;
        GLint vertex_array_binding = 0;
        // Owned-location attribute state on the no-VAO path.
        GLint attrib_enabled = 0, attrib_size = 0, attrib_type = 0, attrib_stride = 0;
        GLint attrib_normalized = 0, attrib_buffer = 0;
        void *attrib_pointer = nullptr;
        bool track_attrib = false;

        void capture(const Gles2Capabilities &caps) {
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active_texture);
            for (GLuint unit = 0; unit < textures.size(); ++unit) {
                glActiveTexture(GL_TEXTURE0 + unit);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &textures[unit]);
            }
            glActiveTexture(active_texture);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer_binding);
            culling = glIsEnabled(GL_CULL_FACE) == GL_TRUE;
            blending = glIsEnabled(GL_BLEND) == GL_TRUE;
            glGetIntegerv(GL_BLEND_SRC_RGB, &blend_source);
            glGetIntegerv(GL_BLEND_DST_RGB, &blend_destination);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_source_alpha);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_destination_alpha);
            glGetIntegerv(GL_BLEND_EQUATION_RGB, &blend_equation_rgb);
            glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blend_equation_alpha);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_SCISSOR_BOX, scissor);
            scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
            vertex_array_binding = 0;
            if (caps.vertex_array_object.available)
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertex_array_binding);
            if (track_attrib) {
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attrib_enabled);
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &attrib_size);
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &attrib_type);
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &attrib_stride);
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &attrib_normalized);
                glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &attrib_buffer);
                glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &attrib_pointer);
            }
        }
    };

    void check_restored(const CallerSnapshot &before, const CallerSnapshot &after) {
        CHECK(after.program == before.program);
        CHECK(after.active_texture == before.active_texture);
        CHECK(after.textures == before.textures);
        CHECK(after.buffer_binding == before.buffer_binding);
        CHECK(after.culling == before.culling);
        CHECK(after.blending == before.blending);
        CHECK(after.blend_source == before.blend_source);
        CHECK(after.blend_destination == before.blend_destination);
        CHECK(after.blend_source_alpha == before.blend_source_alpha);
        CHECK(after.blend_destination_alpha == before.blend_destination_alpha);
        CHECK(after.blend_equation_rgb == before.blend_equation_rgb);
        CHECK(after.blend_equation_alpha == before.blend_equation_alpha);
        CHECK(std::equal(
            std::begin(before.viewport), std::end(before.viewport), std::begin(after.viewport)));
        CHECK(after.scissor_enabled == before.scissor_enabled);
        CHECK(std::equal(
            std::begin(before.scissor), std::end(before.scissor), std::begin(after.scissor)));
        CHECK(after.vertex_array_binding == before.vertex_array_binding);
        CHECK(after.attrib_enabled == before.attrib_enabled);
        CHECK(after.attrib_size == before.attrib_size);
        CHECK(after.attrib_type == before.attrib_type);
        CHECK(after.attrib_stride == before.attrib_stride);
        CHECK(after.attrib_normalized == before.attrib_normalized);
        CHECK(after.attrib_pointer == before.attrib_pointer);
        CHECK(after.attrib_buffer == before.attrib_buffer);
        CHECK(glGetError() == GL_NO_ERROR);
    }

    // ---- Fade texel model: normalized ES2-core RGBA8 ----

    struct Texel {
        float r, g, b, a;
    };

    [[nodiscard]] Texel source_texel(unsigned x, unsigned y) noexcept {
        return {(x + 1) * 24 / 255.0F, (y + 1) * 32 / 255.0F, 64.0F / 255.0F, 1.0F};
    }

    [[nodiscard]] std::uint8_t byte(float value) noexcept {
        return static_cast<std::uint8_t>(std::lround(255.0F * std::clamp(value, 0.0F, 1.0F)));
    }

    [[nodiscard]] std::array<std::uint8_t, PIXEL_BYTES> read_pixels() {
        std::array<std::uint8_t, PIXEL_BYTES> pixels{};
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        check(glGetError() == GL_NO_ERROR, "pixel readback failed");
        return pixels;
    }

    // One pixel at (x, y), y counted from the bottom like glReadPixels rows.
    [[nodiscard]] std::array<std::uint8_t, 4> pixel_at(
        const std::array<std::uint8_t, PIXEL_BYTES> &pixels, unsigned x, unsigned y) noexcept {
        const std::size_t offset = (y * WIDTH + x) * 4;
        return {pixels[offset], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3]};
    }

    // The fade fragment: color = vec4(source.rgb * tint, source.a) * coverage,
    // or vec4(source.r * coverage) under the blur mask.
    [[nodiscard]] std::array<std::uint8_t, 4> expected_fade_pixel(
        unsigned x, unsigned y, float coverage, const std::array<float, 3> &tint, bool blur) {
        const Texel texel = source_texel(x, y);
        if (blur) {
            const std::uint8_t weight = byte(texel.r * coverage);
            return {weight, weight, weight, weight};
        }
        return {byte(texel.r * tint[0] * coverage),
            byte(texel.g * tint[1] * coverage),
            byte(texel.b * tint[2] * coverage),
            byte(texel.a * coverage)};
    }

    const std::array<float, 3> TINT{1.0F, 0.5F, 0.25F};

    [[nodiscard]] Values tint_values() {
        return {Value{ValueType::Vec3, {TINT[0], TINT[1], TINT[2], 0}, 0}};
    }

    [[nodiscard]] Frame fade_frame(float progress, Event event) noexcept {
        Frame frame;
        frame.progress = progress;
        frame.event = event;
        return frame;
    }

    void run_fade_draws(const Gles2Capabilities &caps,
        const Package &package,
        const Pass &pass,
        const Gles2SidecarOutcome &vertex,
        const Gles2SidecarOutcome &fragment) {
        // The borrowed source: normalized RGBA8, NEAREST, identity
        // rect (hypr_source_uv = hypr_domain = (0, 0, 1, 1)) so every pixel
        // maps to its own texel center.
        std::array<std::uint8_t, PIXELS * 4> texels{};
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const Texel texel = source_texel(x, y);
                const std::size_t offset = (y * WIDTH + x) * 4;
                texels[offset] = byte(texel.r);
                texels[offset + 1] = byte(texel.g);
                texels[offset + 2] = byte(texel.b);
                texels[offset + 3] = byte(texel.a);
            }
        }
        GLuint source_texture = 0;
        glGenTextures(1, &source_texture);
        check(source_texture != 0, "source texture generation failed");
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        check(glGetError() == GL_NO_ERROR, "source texture upload failed");

        const auto prepared = Gles2RasterPass::prepare(caps, package, pass, vertex, fragment);
        check(static_cast<bool>(prepared), prepared ? "" : prepared.error());

        // Distinctive caller state around the draws.
        const GLuint caller_program = glCreateProgram();
        check(caller_program != 0, "caller program creation failed");
        const char *const caller_vertex =
            "attribute float a_caller;\nvoid main() { gl_Position = vec4(a_caller); }";
        const char *const caller_fragment = "void main() { gl_FragColor = vec4(1.0); }";
        const GLuint caller_shader_vertex = glCreateShader(GL_VERTEX_SHADER);
        const GLuint caller_shader_fragment = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(caller_shader_vertex, 1, &caller_vertex, nullptr);
        glShaderSource(caller_shader_fragment, 1, &caller_fragment, nullptr);
        glCompileShader(caller_shader_vertex);
        glCompileShader(caller_shader_fragment);
        glAttachShader(caller_program, caller_shader_vertex);
        glAttachShader(caller_program, caller_shader_fragment);
        glLinkProgram(caller_program);
        glDeleteShader(caller_shader_vertex);
        glDeleteShader(caller_shader_fragment);
        GLint linked = GL_FALSE;
        glGetProgramiv(caller_program, GL_LINK_STATUS, &linked);
        check(linked == GL_TRUE, "caller program link failed");

        GLuint caller_buffer = 0, caller_texture0 = 0, caller_texture1 = 0;
        glGenBuffers(1, &caller_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, caller_buffer);
        const std::array<float, 4> caller_data{0.25F, 0.5F, 0.75F, 1.0F};
        glBufferData(GL_ARRAY_BUFFER, sizeof(caller_data), caller_data.data(), GL_STATIC_DRAW);
        glGenTextures(1, &caller_texture0);
        glBindTexture(GL_TEXTURE_2D, caller_texture0);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glActiveTexture(GL_TEXTURE1);
        glGenTextures(1, &caller_texture1);
        glBindTexture(GL_TEXTURE_2D, caller_texture1);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glActiveTexture(GL_TEXTURE1);
        glUseProgram(caller_program);
        glEnable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDisable(GL_DITHER);
        glDisable(GL_DEPTH_TEST);
        check(glGetError() == GL_NO_ERROR, "caller state setup failed");

        Source source;
        source.texture = source_texture;
        source.width = WIDTH;
        source.height = HEIGHT;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.width = WIDTH;
        target.height = HEIGHT;
        target.domain = {0, 0, 1, 1};

        // Clear first (default mask), then the masked draw proves the executor
        // respects and never rewrites the color mask: red stays at the clear
        // value while green/blue/alpha carry the fade result.
        glClearColor(0.0F, 0.2F, 0.4F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
        CallerSnapshot before{};
        before.capture(caps);
        const auto drawn =
            prepared->draw(fade_frame(0.25F, Event::Open), source, target, tint_values());
        check(static_cast<bool>(drawn), drawn ? "" : drawn.error());
        const auto pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto expected = expected_fade_pixel(x, y, 0.25F, TINT, false);
                const auto actual = pixel_at(pixels, x, y);
                CHECK(actual[0] == 0);  // red masked off through the draw
                CHECK(actual[1] == expected[1]);
                CHECK(actual[2] == expected[2]);
                CHECK(actual[3] == expected[3]);
            }
        }
        CallerSnapshot after{};
        after.capture(caps);
        check_restored(before, after);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        // Event Close flips coverage to 1 - progress.
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        before.capture(caps);
        const auto drawn_closing =
            prepared->draw(fade_frame(0.25F, Event::Close), source, target, tint_values());
        check(static_cast<bool>(drawn_closing), drawn_closing ? "" : drawn_closing.error());
        const auto closing_pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto expected = expected_fade_pixel(x, y, 0.75F, TINT, false);
                const auto actual = pixel_at(closing_pixels, x, y);
                CHECK(std::equal(actual.begin(), actual.end(), expected.begin()));
            }
        }
        after.capture(caps);
        check_restored(before, after);

        // The blur mask path: premultiplied gray weighted by the source red.
        target.blur_mask = true;
        glClear(GL_COLOR_BUFFER_BIT);
        before.capture(caps);
        const auto drawn_blurred =
            prepared->draw(fade_frame(0.5F, Event::Open), source, target, tint_values());
        check(static_cast<bool>(drawn_blurred), drawn_blurred ? "" : drawn_blurred.error());
        const auto blurred_pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto expected = expected_fade_pixel(x, y, 0.5F, TINT, true);
                const auto actual = pixel_at(blurred_pixels, x, y);
                CHECK(std::equal(actual.begin(), actual.end(), expected.begin()));
            }
        }
        after.capture(caps);
        check_restored(before, after);
        target.blur_mask = false;

        // Premultiplied blending over a cleared backdrop: src + dst * (1 - srcA).
        Pass premultiplied = pass;
        premultiplied.blend = BlendMode::Premultiplied;
        const auto blended_pass =
            Gles2RasterPass::prepare(caps, package, premultiplied, vertex, fragment);
        check(static_cast<bool>(blended_pass), blended_pass ? "" : blended_pass.error());
        glDisable(GL_BLEND);
        constexpr std::array<float, 4> backdrop{0.0F, 64.0F / 255.0F, 102.0F / 255.0F, 1.0F};
        glClearColor(backdrop[0], backdrop[1], backdrop[2], backdrop[3]);
        glClear(GL_COLOR_BUFFER_BIT);
        before.capture(caps);
        const auto drawn_blended =
            blended_pass->draw(fade_frame(0.5F, Event::Open), source, target, tint_values());
        check(static_cast<bool>(drawn_blended), drawn_blended ? "" : drawn_blended.error());
        const auto blended_pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const Texel texel = source_texel(x, y);
                const float coverage = 0.5F;
                const Texel source_pixel{texel.r * TINT[0] * coverage,
                    texel.g * TINT[1] * coverage,
                    texel.b * TINT[2] * coverage,
                    texel.a * coverage};
                const auto actual = pixel_at(blended_pixels, x, y);
                CHECK(actual[0] == byte(source_pixel.r + backdrop[0] * (1.0F - source_pixel.a)));
                CHECK(actual[1] == byte(source_pixel.g + backdrop[1] * (1.0F - source_pixel.a)));
                CHECK(actual[2] == byte(source_pixel.b + backdrop[2] * (1.0F - source_pixel.a)));
                CHECK(actual[3] == byte(source_pixel.a + backdrop[3] * (1.0F - source_pixel.a)));
            }
        }
        after.capture(caps);
        check_restored(before, after);

        // The borrowed source is nearest-filtered by its owner. The shader path
        // uses linear sampling even on ES2, then returns the texture unchanged.
        Source shifted = source;
        shifted.uv[0] = 0.25F / WIDTH;
        shifted.uv[2] = 1.0F - shifted.uv[0];
        const auto sampled =
            prepared->draw(fade_frame(1.0F, Event::Open), shifted, target, tint_values());
        check(static_cast<bool>(sampled), sampled ? "" : sampled.error());
        constexpr float next_weight = 0.25F;  // First tap clamps to the crop’s half-texel edge.
        CHECK(pixel_at(read_pixels(), 0, 0)[0] == byte(source_texel(0, 0).r * (1.0F - next_weight) +
                                                       source_texel(1, 0).r * next_weight));
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        GLint caller_filter = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &caller_filter);
        CHECK(caller_filter == GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, caller_texture0);
        glActiveTexture(GL_TEXTURE1);

        // Draw-time declines run before the first GL call: state stays intact.
        before.capture(caps);
        CHECK(!prepared->draw(fade_frame(0.25F, Event::Open), source, target, Values{}));
        after.capture(caps);
        check_restored(before, after);

        const std::vector<Clip> clips{
            Clip{0, 0, static_cast<GLsizei>(WIDTH), static_cast<GLsizei>(HEIGHT)}};
        Target clipped = target;
        clipped.clips = clips;
        before.capture(caps);
        CHECK(!prepared->draw(fade_frame(0.25F, Event::Open), source, clipped, tint_values()));
        after.capture(caps);
        check_restored(before, after);

        Source textureless = source;
        textureless.texture = 0;
        before.capture(caps);
        CHECK(!prepared->draw(fade_frame(0.25F, Event::Open), textureless, target, tint_values()));
        after.capture(caps);
        check_restored(before, after);

        Source extentless = source;
        extentless.width = 0;
        before.capture(caps);
        CHECK(!prepared->draw(fade_frame(0.25F, Event::Open), extentless, target, tint_values()));
        after.capture(caps);
        check_restored(before, after);

        const Values wrong_type{Value{ValueType::Int, {}, 1}};
        before.capture(caps);
        CHECK(!prepared->draw(fade_frame(0.25F, Event::Open), source, target, wrong_type));
        after.capture(caps);
        check_restored(before, after);

        // A declined prepare leaves every GL query untouched.
        Pass declined = pass;
        declined.mesh = 0;
        before.capture(caps);
        CHECK(!Gles2RasterPass::prepare(caps, package, declined, vertex, fragment));
        after.capture(caps);
        check_restored(before, after);

        // The ExplicitRebinding variant draws the same pixels and restores the
        // caller array buffer binding and owned-location attribute state the
        // VAO path never touches.
        if (caps.vertex_array_object.available) {
            auto rebinding_caps = caps;
            rebinding_caps.vertex_array_object.available = false;
            const auto rebinding_pass =
                Gles2RasterPass::prepare(rebinding_caps, package, pass, vertex, fragment);
            check(static_cast<bool>(rebinding_pass), rebinding_pass ? "" : rebinding_pass.error());
            glClear(GL_COLOR_BUFFER_BIT);
            glBindBuffer(GL_ARRAY_BUFFER, caller_buffer);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_TRUE, 8, nullptr);
            glDisableVertexAttribArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            CallerSnapshot rebinding_before{};
            rebinding_before.track_attrib = true;
            rebinding_before.capture(rebinding_caps);
            const auto drawn_rebinding =
                rebinding_pass->draw(fade_frame(0.25F, Event::Open), source, target, tint_values());
            check(
                static_cast<bool>(drawn_rebinding), drawn_rebinding ? "" : drawn_rebinding.error());
            const auto rebinding_pixels = read_pixels();
            for (unsigned y = 0; y < HEIGHT; ++y) {
                for (unsigned x = 0; x < WIDTH; ++x) {
                    const auto expected = expected_fade_pixel(x, y, 0.25F, TINT, false);
                    const auto actual = pixel_at(rebinding_pixels, x, y);
                    CHECK(actual[0] == expected[0]);
                    CHECK(actual[1] == expected[1]);
                    CHECK(actual[2] == expected[2]);
                    CHECK(actual[3] == expected[3]);
                }
            }
            CallerSnapshot rebinding_after{};
            rebinding_after.track_attrib = true;
            rebinding_after.capture(rebinding_caps);
            check_restored(rebinding_before, rebinding_after);
        }

        {
            // Exercise the public path against an attachment not bound by the caller.
            GLuint output = 0, framebuffer = 0;
            glGenTextures(1, &output);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, output);
            glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, caller_texture0);
            glActiveTexture(GL_TEXTURE1);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(1, 2, 2, 1);
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, 1, 1);

            hyprimate::shader::Program program;
            hyprimate::shader::Instance instance;
            std::string error;
            const bool prepared_program = program.initialize(package, tint_values(), error);
            check(prepared_program, error);
            const bool initialized = instance.initialize(program, WIDTH, HEIGHT, error);
            check(initialized, error);
            auto frame = fade_frame(0.25F, Event::Open);
            frame.tick = 1;
            frame.width = WIDTH;
            frame.height = HEIGHT;
            instance.advance(frame);

            bool submitted = false;
            Target offscreen = target;
            offscreen.framebuffer = framebuffer;
            offscreen.texture = output;
            offscreen.submitted = &submitted;
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            before.capture(caps);
            CHECK(!instance.render(source, offscreen, false, error));
            CHECK(!submitted);
            Source aliased = source;
            aliased.texture = output;
            CHECK(!instance.render(aliased, offscreen, true, error));
            CHECK(!submitted);
            auto unnamed_attachment = offscreen;
            unnamed_attachment.texture = 0;
            CHECK(!instance.render(aliased, unnamed_attachment, true, error));
            CHECK(!submitted);
            after.capture(caps);
            check_restored(before, after);

            const auto check_render = [&](bool live, float coverage, bool opaque = false) {
                submitted = false;
                const bool rendered = instance.render(source, offscreen, live, error);
                check(rendered, error);
                CHECK(submitted);
                after.capture(caps);
                check_restored(before, after);
                GLint current_framebuffer = -1;
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &current_framebuffer);
                CHECK(current_framebuffer == 0);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                const auto pixels = read_pixels();
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                for (unsigned y = 0; y < HEIGHT; ++y) {
                    for (unsigned x = 0; x < WIDTH; ++x) {
                        auto expected = expected_fade_pixel(x, y, coverage, TINT, false);
                        if (opaque) expected[3] = 255;
                        CHECK(pixel_at(pixels, x, y) == expected);
                    }
                }
            };
            check_render(true, 0.25F);
            frame.tick = 2;
            frame.event = Event::Close;
            instance.advance(frame);
            check_render(false, 0.25F);
            check_render(true, 0.75F);

            // A direct composite must add Fade over opaque host pixels rather
            // than clearing alpha or replacing it with the source coverage.
            CHECK(program.can_composite_direct());
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            offscreen.composite = true;
            check_render(false, 0.75F, true);

            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &output);
        }

        // The same authored volume shader must honor the package's sampling
        // policy and keep its atlas resident in the pinned Program generation.
        Package volume_package = package;
        volume_package.version = 2;
        volume_package.parameters.clear();
        volume_package.blur_mask = false;
        auto &volume_pass = volume_package.passes.front();
        volume_pass.inputs.push_back({"density", {ResourceKind::Texture, 0, Side::Single}});
        volume_pass.fragment = R"GLSL(
precision highp sampler3D;
uniform sampler3D density;
layout(location = 0) out vec4 color;
void main() {
    float sampled = texture(density, vec3(0.5)).r;
    color = vec4(sampled, 0.0, 0.0, 1.0);
}
)GLSL";
        Texture volume;
        volume.name = "density_volume";
        volume.format = Format::R8;
        volume.image_width = volume.image_height = volume.image_depth = 2;
        volume.image = {16, 32, 48, 64, 80, 96, 112, 128};
        volume_package.textures.push_back(std::move(volume));
        for (const bool linear : {false, true}) {
            volume_package.textures.front().linear = linear;
            hyprimate::shader::Program program;
            hyprimate::shader::Instance instance;
            std::string error;
            before.capture(caps);
            const bool prepared_volume = program.initialize(volume_package, {}, error);
            check(prepared_volume, error);
            const bool initialized = instance.initialize(program, WIDTH, HEIGHT, error);
            check(initialized, error);
            CHECK(!instance.fits_ancillary(MAX_INSTANCE_BYTES));
            program.release();
            const bool rendered = instance.render(source, target, true, error);
            check(rendered, error);
            after.capture(caps);
            check_restored(before, after);
            const auto pixels = read_pixels();
            const std::array<std::uint8_t, 4> expected{
                static_cast<std::uint8_t>(linear ? 72 : 128), 0, 0, 255};
            for (unsigned y = 0; y < HEIGHT; ++y) {
                for (unsigned x = 0; x < WIDTH; ++x) CHECK(pixel_at(pixels, x, y) == expected);
            }
        }

        glUseProgram(0);
        glDeleteProgram(caller_program);
        glDeleteBuffers(1, &caller_buffer);
        glDeleteTextures(1, &caller_texture0);
        glDeleteTextures(1, &caller_texture1);
        glDeleteTextures(1, &source_texture);
    }

    void run_mrt_draws(const Gles2Capabilities &caps, bool require_split) {
        check(!require_split || !caps.draw_buffers.available,
            "--require-mrt-split needs GL_EXT_draw_buffers disabled");
        Package package;
        package.version = 2;
        Texture first, second;
        first.name = "first";
        second.name = "second";
        first.lifetime = second.lifetime = Lifetime::Transient;
        first.size.width = second.size.width = WIDTH;
        first.size.height = second.size.height = HEIGHT;
        package.textures = {first, second};

        Pass produce;
        produce.name = "produce";
        produce.vertex = default_vertex();
        produce.outputs = {{ResourceKind::Texture, 0}, {ResourceKind::Texture, 1}};
        produce.fragment = R"GLSL(
layout(location = 0) out vec4 first_color;
layout(location = 1) out vec4 second_color;
void main() {
    vec4 source = hypr_sample_source(hypr_window_uv());
    first_color = vec4(source.r, 0.25, 0.0, 1.0);
    second_color = vec4(0.0, source.g, 0.5, 1.0);
}
)GLSL";
        Pass combine;
        combine.name = "combine";
        combine.vertex = default_vertex();
        combine.inputs = {
            {"first", {ResourceKind::Texture, 0}}, {"second", {ResourceKind::Texture, 1}}};
        combine.outputs = {{ResourceKind::Output}};
        combine.fragment = R"GLSL(
uniform sampler2D first;
uniform sampler2D second;
layout(location = 0) out vec4 color;
void main() {
    vec4 a = texture(first, hypr_window_uv());
    vec4 b = texture(second, hypr_window_uv());
    color = vec4(a.r, b.g, a.g + b.b, 1.0);
}
)GLSL";
        package.passes = {produce, combine};

        std::array<std::uint8_t, PIXEL_BYTES> texels{};
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto offset = (y * WIDTH + x) * 4;
                texels[offset] = byte(source_texel(x, y).r);
                texels[offset + 1] = byte(source_texel(x, y).g);
                texels[offset + 2] = 0;
                texels[offset + 3] = 255;
            }
        GLuint source_texture = 0;
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        check(glGetError() == GL_NO_ERROR, "MRT source upload failed");

        Program program;
        Instance instance;
        std::string error;
        const bool program_ready = program.initialize(package, {}, error);
        check(program_ready, error);
        const bool instance_ready = instance.initialize(program, WIDTH, HEIGHT, error);
        check(instance_ready, error);
        Frame frame;
        frame.tick = 1;
        frame.width = WIDTH;
        frame.height = HEIGHT;
        instance.advance(frame);
        Source source;
        source.texture = source_texture;
        source.width = WIDTH;
        source.height = HEIGHT;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.width = WIDTH;
        target.height = HEIGHT;
        target.domain = {0, 0, 1, 1};
        check(instance.render(source, target, true, error), error);
        const auto pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                // Blue is the sum of two RGBA8-quantized constants (64 + 128) / 255.
                const std::array<std::uint8_t, 4> expected{
                    byte(source_texel(x, y).r), byte(source_texel(x, y).g), 192, 255};
                CHECK(pixel_at(pixels, x, y) == expected);
            }
        CHECK(instance.statistics().render_passes == 2);
        CHECK(instance.statistics().draws == (caps.draw_buffers.available ? 2 : 3));

        Program alias;
        auto feedback = package;
        feedback.passes[0].inputs.push_back({"first", {ResourceKind::Texture, 0}});
        CHECK(!alias.initialize(feedback, {}, error));
        CHECK(error.find("read before producer") != std::string::npos);

        Program volume;
        auto volume_output = package;
        volume_output.textures[0].image_depth = 1;
        CHECK(!volume.initialize(volume_output, {}, error));
        CHECK(error.find("invalid R8 volume asset") != std::string::npos);
        if (error.find("single-sided 2D texture") == std::string::npos)
            glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "MRT runtime test left a GL error");
    }

    // Persistent ping-pong state across frames: an initialize pass seeds it, an
    // iterated update pass advances it once per committed tick, and the render
    // pass presents the current read side. Every stored value is quantized to
    // RGBA8, which the expectations model exactly.
    void run_ping_pong_draws() {
        Package package;
        package.version = 2;
        Texture state;
        state.name = "state";
        state.ping_pong = true;
        state.size.width = WIDTH;
        state.size.height = HEIGHT;
        package.textures = {state};
        constexpr Ref read_state{ResourceKind::Texture, 0, Side::Read};
        constexpr Ref write_state{ResourceKind::Texture, 0, Side::Write};

        Pass seed;
        seed.name = "seed";
        seed.phase = Phase::Initialize;
        seed.vertex = default_vertex();
        seed.outputs = {write_state};
        seed.fragment = R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = vec4(0.4, 0.4, 0.4, 1.0); }
)GLSL";
        Pass step;
        step.name = "step";
        step.phase = Phase::Update;
        step.vertex = default_vertex();
        step.iterations = 2;
        step.clear = false;
        step.inputs = {{"previous", read_state}};
        step.outputs = {write_state};
        step.fragment = R"GLSL(
uniform sampler2D previous;
layout(location = 0) out vec4 color;
void main() {
    vec3 prior = texture(previous, hypr_window_uv()).rgb;
    color = vec4(prior * 0.5 + 0.125 + float(hypr_iteration) * 0.0625, 1.0);
}
)GLSL";
        Pass present;
        present.name = "present";
        present.vertex = default_vertex();
        present.inputs = {{"state", read_state}};
        present.outputs = {{ResourceKind::Output}};
        present.fragment = R"GLSL(
uniform sampler2D state;
layout(location = 0) out vec4 color;
void main() { color = texture(state, hypr_window_uv()); }
)GLSL";
        package.passes = {seed, step, present};

        std::array<std::uint8_t, PIXEL_BYTES> texels{};
        for (unsigned i = 0; i < WIDTH * HEIGHT; ++i) texels[i * 4 + 3] = 255;
        GLuint source_texture = 0;
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        check(glGetError() == GL_NO_ERROR, "ping-pong source upload failed");

        Program program;
        Instance instance;
        std::string error;
        const bool program_ready = program.initialize(package, {}, error);
        check(program_ready, error);
        const bool instance_ready = instance.initialize(program, WIDTH, HEIGHT, error);
        check(instance_ready, error);

        Source source;
        source.texture = source_texture;
        source.width = WIDTH;
        source.height = HEIGHT;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.width = WIDTH;
        target.height = HEIGHT;
        target.domain = {0, 0, 1, 1};
        const auto expect_gray = [&](std::uint8_t value, const char *label) {
            const auto pixels = read_pixels();
            const std::array<std::uint8_t, 4> expected{value, value, value, 255};
            for (unsigned y = 0; y < HEIGHT; ++y)
                for (unsigned x = 0; x < WIDTH; ++x)
                    if (pixel_at(pixels, x, y) != expected) {
                        const auto actual = pixel_at(pixels, x, y);
                        throw std::runtime_error(
                            std::string{label} + ": pixel (" + std::to_string(x) + ", " +
                            std::to_string(y) + ") is " + std::to_string(actual[0]) + "," +
                            std::to_string(actual[1]) + "," + std::to_string(actual[2]) + "," +
                            std::to_string(actual[3]) + ", expected " + std::to_string(value));
                    }
        };
        // Seed 0.4 -> 102. Tick 1 iteration 0: 102/255*0.5+0.125 -> 83;
        // iteration 1: 83/255*0.5+0.125+0.0625 -> 89.
        Frame frame;
        frame.tick = 1;
        frame.width = WIDTH;
        frame.height = HEIGHT;
        instance.advance(frame);
        const bool first = instance.render(source, target, true, error);
        check(first, error);
        expect_gray(89, "first tick");
        CHECK(instance.statistics().initialize_passes == 1);
        CHECK(instance.statistics().update_passes == 2);
        CHECK(instance.statistics().render_passes == 1);
        CHECK(instance.statistics().draws == 4);

        // Without a new tick the persistent state does not advance.
        const bool repeat = instance.render(source, target, true, error);
        check(repeat, error);
        expect_gray(89, "repeated render");
        CHECK(instance.statistics().update_passes == 2);

        // Tick 2: 89 -> 76 -> 86; the seed does not run again.
        frame.tick = 2;
        instance.advance(frame);
        const bool second = instance.render(source, target, true, error);
        check(second, error);
        expect_gray(86, "second tick");
        CHECK(instance.statistics().initialize_passes == 1);
        CHECK(instance.statistics().update_passes == 4);

        Program owner_extent;
        auto declined = package;
        declined.textures[0].first_owner_extent = true;
        CHECK(!owner_extent.initialize(declined, {}, error));
        Program iterated_final;
        declined = package;
        declined.passes.back().iterations = 2;
        CHECK(!iterated_final.initialize(declined, {}, error));
        CHECK(error.find("single render iteration") != std::string::npos);
        glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "ping-pong runtime test left a GL error");
    }

    // ---- static mesh + depth: the admitted GLES 2.0 raster contract ----

    // One named depth attachment shared by three passes: the first clears and
    // writes it, the second and third load it without writing. Every claim is
    // a pixel: the nearer quad wins, the farther one is hidden, and the
    // write-disabled passes leave the stored depth exactly where the first
    // pass put it (a third pass over the same near geometry stays hidden only
    // while the depth buffer still holds the near value).
    [[nodiscard]] Package depth_package() {
        Package package;
        package.version = 2;
        Texture scene;
        scene.name = "scene";
        scene.lifetime = Lifetime::Transient;
        scene.size.width = WIDTH;
        scene.size.height = HEIGHT;
        package.textures = {scene};
        Mesh near_mesh, far_mesh;
        near_mesh.name = "near";
        near_mesh.primitive = Primitive::TriangleStrip;
        near_mesh.count = 4;
        far_mesh = near_mesh;
        far_mesh.name = "far";
        package.meshes = {near_mesh, far_mesh};

        // gl_VertexID is the only geometry source: a four-vertex strip traces
        // one fullscreen quad, and the vertex stage places it at an explicit
        // NDC depth so the ordering is the fixture's, not the driver's. The
        // UV decomposition avoids '%': the ES2 sidecar does not lower integer
        // modulo, and floor-based arithmetic is ES2-core either way.
        constexpr const char *NEAR_VERTEX = R"GLSL(
out vec2 hypr_uv;
void main() {
    float id = float(gl_VertexID);
    hypr_uv = vec2(id - 2.0 * floor(id / 2.0),
                   floor(id / 2.0) - 2.0 * floor(floor(id / 2.0) / 2.0));
    gl_Position = vec4(hypr_uv * 2.0 - 1.0, -0.5, 1.0);
}
)GLSL";
        constexpr const char *FAR_VERTEX = R"GLSL(
out vec2 hypr_uv;
void main() {
    float id = float(gl_VertexID);
    hypr_uv = vec2(id - 2.0 * floor(id / 2.0),
                   floor(id / 2.0) - 2.0 * floor(floor(id / 2.0) / 2.0));
    gl_Position = vec4(hypr_uv * 2.0 - 1.0, 0.5, 1.0);
}
)GLSL";
        constexpr const char *NEAR_FRAGMENT = R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0, 0.0, 0.0, 1.0); }
)GLSL";
        constexpr const char *FAR_FRAGMENT = R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = vec4(0.0, 1.0, 0.0, 1.0); }
)GLSL";
        constexpr const char *AGAIN_FRAGMENT = R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = vec4(0.0, 0.0, 1.0, 1.0); }
)GLSL";
        constexpr const char *PRESENT_FRAGMENT = R"GLSL(
uniform sampler2D scene;
layout(location = 0) out vec4 color;
void main() { color = texture(scene, hypr_uv); }
)GLSL";

        Pass depth_near;
        depth_near.name = "depth_near";
        depth_near.vertex = NEAR_VERTEX;
        depth_near.fragment = NEAR_FRAGMENT;
        depth_near.mesh = 0;
        depth_near.outputs = {{ResourceKind::Texture, 0}};
        depth_near.depth_test = DepthTest::Less;
        depth_near.depth_attachment = DepthAttachmentOptions{"scene_depth", true, true};
        depth_near.clear = true;
        Pass depth_far;
        depth_far.name = "depth_far";
        depth_far.vertex = FAR_VERTEX;
        depth_far.fragment = FAR_FRAGMENT;
        depth_far.mesh = 1;
        depth_far.outputs = {{ResourceKind::Texture, 0}};
        depth_far.depth_test = DepthTest::Less;
        depth_far.depth_attachment = DepthAttachmentOptions{"scene_depth", false, false};
        depth_far.clear = false;
        Pass depth_again;
        depth_again.name = "depth_again";
        depth_again.vertex = NEAR_VERTEX;
        depth_again.fragment = AGAIN_FRAGMENT;
        depth_again.mesh = 0;
        depth_again.outputs = {{ResourceKind::Texture, 0}};
        depth_again.depth_test = DepthTest::Less;
        depth_again.depth_attachment = DepthAttachmentOptions{"scene_depth", false, false};
        depth_again.clear = false;
        Pass present;
        present.name = "present";
        present.vertex = default_vertex();
        present.fragment = PRESENT_FRAGMENT;
        present.inputs = {{"scene", {ResourceKind::Texture, 0}}};
        present.outputs = {{ResourceKind::Output}};
        package.passes = {depth_near, depth_far, depth_again, present};
        return package;
    }

    void run_depth_draws(const Gles2Capabilities &caps) {
        const Package package = depth_package();

        std::array<std::uint8_t, PIXEL_BYTES> texels{};
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) texels[(y * WIDTH + x) * 4 + 3] = 255;
        GLuint source_texture = 0;
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        check(glGetError() == GL_NO_ERROR, "depth source upload failed");

        GLuint output = 0, framebuffer = 0;
        glGenTextures(1, &output);
        glBindTexture(GL_TEXTURE_2D, output);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "depth framebuffer is incomplete");

        Program program;
        Instance instance;
        std::string error;
        const bool program_ready = program.initialize(package, {}, error);
        check(program_ready, error);
        const bool instance_ready = instance.initialize(program, WIDTH, HEIGHT, error);
        check(instance_ready, error);
        Frame frame;
        frame.tick = 1;
        frame.width = WIDTH;
        frame.height = HEIGHT;
        instance.advance(frame);
        Source source;
        source.texture = source_texture;
        source.width = WIDTH;
        source.height = HEIGHT;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.framebuffer = framebuffer;
        target.texture = output;
        target.width = WIDTH;
        target.height = HEIGHT;
        target.domain = {0, 0, 1, 1};

        // The caller owns a depth attachment and distinctive depth state around
        // the draw; none of it may survive the render.
        GLuint caller_depth = 0;
        glGenRenderbuffers(1, &caller_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, WIDTH, HEIGHT);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferRenderbuffer(
            GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glEnable(GL_DEPTH_TEST);
        glClearDepthf(0.25F);
        GLint depth_func_before = 0, depth_attachment_before = 0;
        GLboolean depth_mask_before = GL_TRUE;
        GLfloat depth_clear_before = 0;
        glGetIntegerv(GL_DEPTH_FUNC, &depth_func_before);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_before);
        glGetFloatv(GL_DEPTH_CLEAR_VALUE, &depth_clear_before);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
            GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
            &depth_attachment_before);

        const bool rendered = instance.render(source, target, true, error);
        check(rendered, error);

        GLint depth_func_after = 0, depth_attachment_after = 0;
        GLboolean depth_mask_after = GL_TRUE;
        GLfloat depth_clear_after = 0;
        glGetIntegerv(GL_DEPTH_FUNC, &depth_func_after);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_after);
        glGetFloatv(GL_DEPTH_CLEAR_VALUE, &depth_clear_after);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
            GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
            &depth_attachment_after);
        CHECK(glIsEnabled(GL_DEPTH_TEST) == GL_TRUE);
        CHECK(depth_func_after == depth_func_before);
        CHECK(depth_mask_after == depth_mask_before);
        CHECK(depth_clear_after == depth_clear_before);
        CHECK(depth_attachment_after == depth_attachment_before);
        glDeleteRenderbuffers(1, &caller_depth);

        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        const auto pixels = read_pixels();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::array<std::uint8_t, 4> expected{255, 0, 0, 255};
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto actual = pixel_at(pixels, x, y);
                CHECK(std::equal(actual.begin(), actual.end(), expected.begin()));
                // The farther quad never reaches a pixel, and neither does the
                // replayed near quad: the depth buffer still holds the first
                // pass's value, so Less rejects the equal depth.
                CHECK(actual[1] == 0);
                CHECK(actual[2] == 0);
            }
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &output);
        glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "depth runtime test left a GL error");
    }

    // P0-1 & P0-2 regressions:
    //  1. Single-pass depth-tested package renders and depth-occludes accurately.
    //  2. Re-initializing that single-pass depth instance at a new size
    //     reallocates the depth renderbuffer and renders cleanly at the new extent.
    //  3. Rendering a final-pass depth effect into a target whose extent differs
    //     from Instance::initialize declines cleanly without mutating the
    //     caller's FBO attachment or leaving GL errors.
    //  4. Two-pass shared depth where pass 1 has clear=true, write=false does not
    //     occlude pass 2's farther geometry.
    void run_p0_depth_regressions() {
        constexpr const char *SINGLE_PASS_VERTEX = R"GLSL(
out vec4 v_color;
void main() {
    float id = float(gl_VertexID);
    bool is_far = id >= 3.0;
    float local = is_far ? (id - 3.0) : id;
    vec2 pos = vec2(-1.0, -1.0);
    if (local > 0.5 && local < 1.5) pos = vec2(3.0, -1.0);
    else if (local >= 1.5) pos = vec2(-1.0, 3.0);
    gl_Position = vec4(pos, is_far ? 0.5 : -0.5, 1.0);
    v_color = is_far ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
}
)GLSL";
        constexpr const char *SINGLE_PASS_FRAGMENT = R"GLSL(
in vec4 v_color;
layout(location = 0) out vec4 color;
void main() { color = v_color; }
)GLSL";

        Package single_pass;
        single_pass.version = 2;
        Mesh triangles;
        triangles.name = "two_tris";
        triangles.primitive = Primitive::Triangles;
        triangles.count = 6;
        single_pass.meshes = {triangles};
        Pass only_pass;
        only_pass.name = "depth_only";
        only_pass.vertex = SINGLE_PASS_VERTEX;
        only_pass.fragment = SINGLE_PASS_FRAGMENT;
        only_pass.mesh = 0;
        only_pass.outputs = {{ResourceKind::Output}};
        only_pass.depth_test = DepthTest::Less;
        only_pass.clear = true;
        single_pass.passes = {only_pass};

        GLuint source_texture = 0;
        std::array<std::uint8_t, 4> one_pixel{0, 0, 0, 255};
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, one_pixel.data());

        auto make_fbo = [](unsigned w, unsigned h, GLuint &tex, GLuint &fbo) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                static_cast<GLsizei>(w),
                static_cast<GLsizei>(h),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                nullptr);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "p0 depth fbo incomplete");
        };

        GLuint tex_small = 0, fbo_small = 0;
        GLuint tex_large = 0, fbo_large = 0;
        const unsigned large_w = WIDTH * 2;
        const unsigned large_h = HEIGHT * 2;
        make_fbo(WIDTH, HEIGHT, tex_small, fbo_small);
        make_fbo(large_w, large_h, tex_large, fbo_large);

        Program program;
        Instance instance;
        std::string error;
        const bool prog_ok = program.initialize(std::move(single_pass), {}, error);
        check(prog_ok, "1-pass depth program init: " + error);
        const bool inst_ok = instance.initialize(program, WIDTH, HEIGHT, error);
        check(inst_ok, "1-pass depth instance init: " + error);

        Source source;
        source.texture = source_texture;
        source.width = 1;
        source.height = 1;
        source.uv = {0, 0, 1, 1};

        Frame frame;
        frame.tick = 1;
        frame.width = WIDTH;
        frame.height = HEIGHT;
        instance.advance(frame);

        Target small_target;
        small_target.framebuffer = fbo_small;
        small_target.texture = tex_small;
        small_target.width = WIDTH;
        small_target.height = HEIGHT;
        small_target.domain = {0, 0, 1, 1};
        check(instance.render(source, small_target, true, error),
            "1-pass depth small render: " + error);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_small);
        const auto small_pixels = read_pixels();
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto px = pixel_at(small_pixels, x, y);
                CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
            }

        // Resize the same single-pass depth instance to 2x extent.
        check(instance.initialize(program, large_w, large_h, error),
            "1-pass depth instance resize: " + error);
        frame.tick = 2;
        frame.width = large_w;
        frame.height = large_h;
        instance.advance(frame);
        Target large_target;
        large_target.framebuffer = fbo_large;
        large_target.texture = tex_large;
        large_target.width = large_w;
        large_target.height = large_h;
        large_target.domain = {0, 0, 1, 1};
        check(instance.render(source, large_target, true, error),
            "1-pass depth large render: " + error);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_large);
        std::vector<std::uint8_t> large_pixels(std::size_t{large_w} * large_h * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0,
            0,
            static_cast<GLsizei>(large_w),
            static_cast<GLsizei>(large_h),
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            large_pixels.data());
        for (std::size_t i = 0; i < std::size_t{large_w} * large_h; ++i) {
            CHECK(large_pixels[i * 4 + 0] == 255 && large_pixels[i * 4 + 1] == 0 &&
                  large_pixels[i * 4 + 2] == 0 && large_pixels[i * 4 + 3] == 255);
        }

        // Extent mismatch against the 2x-initialized instance must decline cleanly
        // without mutating the caller's FBO depth attachment or leaving GL errors.
        GLuint caller_depth = 0;
        glGenRenderbuffers(1, &caller_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, caller_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, WIDTH, HEIGHT);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_small);
        glFramebufferRenderbuffer(
            GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, caller_depth);
        error.clear();
        CHECK(!instance.render(source, small_target, true, error));
        CHECK(error.find("does not match initialized capture extent") != std::string::npos);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_small);
        GLint depth_after = 0;
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
            GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
            &depth_after);
        CHECK(static_cast<GLuint>(depth_after) == caller_depth);
        CHECK(glGetError() == GL_NO_ERROR);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        glDeleteRenderbuffers(1, &caller_depth);

        // P0-2: pass 1 has depth_clear=true, depth_write=false (near red quad),
        // pass 2 draws farther green quad against the same depth attachment -> must NOT be
        // occluded.
        Package clear_no_write = depth_package();
        clear_no_write.passes[0].depth_attachment =
            DepthAttachmentOptions{"scene_depth", true, false};
        clear_no_write.passes[1].depth_attachment =
            DepthAttachmentOptions{"scene_depth", false, true};
        // Keep only depth_near, depth_far, and present.
        clear_no_write.passes.erase(clear_no_write.passes.begin() + 2);
        {
            Program p2_prog;
            Instance p2_inst;
            check(p2_prog.initialize(std::move(clear_no_write), {}, error),
                "p0-2 program init: " + error);
            check(
                p2_inst.initialize(p2_prog, WIDTH, HEIGHT, error), "p0-2 instance init: " + error);
            Frame f2;
            f2.tick = 1;
            f2.width = WIDTH;
            f2.height = HEIGHT;
            p2_inst.advance(f2);
            check(p2_inst.render(source, small_target, true, error), "p0-2 render: " + error);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_small);
            const auto p2_pixels = read_pixels();
            for (unsigned y = 0; y < HEIGHT; ++y)
                for (unsigned x = 0; x < WIDTH; ++x) {
                    const auto px = pixel_at(p2_pixels, x, y);
                    CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255);
                }
        }

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo_small);
        glDeleteFramebuffers(1, &fbo_large);
        glDeleteTextures(1, &tex_small);
        glDeleteTextures(1, &tex_large);
        glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "p0 depth regression tests left a GL error");
    }

    // P0-3 regression: non-zero reflected vertex_id.location binds explicitly via
    // glBindAttribLocation, renders identical pixels, and preserves attribute slot
    // state on the software-VAO fallback path.
    void run_vertex_id_location_test(const Gles2Capabilities &caps,
        const Package &package,
        const Pass &pass,
        const Gles2SidecarOutcome &vertex,
        const Gles2SidecarOutcome &fragment) {
        Gles2Capabilities sw_caps = caps;
        sw_caps.vertex_array_object.available = false;

        Gles2SidecarOutcome vertex_loc1 = vertex;
        bool updated = false;
        for (auto &binding : vertex_loc1.bindings) {
            if (binding.kind == Gles2SidecarBindingKind::Attribute &&
                binding.name == "a_vertex_id") {
                binding.location = 1;
                updated = true;
            }
        }
        CHECK(updated);

        const auto pass_loc0 = Gles2RasterPass::prepare(sw_caps, package, pass, vertex, fragment);
        check(static_cast<bool>(pass_loc0), pass_loc0 ? "" : pass_loc0.error());
        const auto pass_loc1 =
            Gles2RasterPass::prepare(sw_caps, package, pass, vertex_loc1, fragment);
        check(static_cast<bool>(pass_loc1), pass_loc1 ? "" : pass_loc1.error());

        GLuint source_tex = 0, out_tex = 0, fbo = 0, caller_vbo = 0;
        std::array<std::uint8_t, PIXEL_BYTES> src_bytes{};
        for (unsigned y = 0; y < HEIGHT; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const auto t = source_texel(x, y);
                const std::size_t o = (y * WIDTH + x) * 4;
                src_bytes[o + 0] = byte(t.r);
                src_bytes[o + 1] = byte(t.g);
                src_bytes[o + 2] = byte(t.b);
                src_bytes[o + 3] = byte(t.a);
            }
        glGenTextures(1, &source_tex);
        glBindTexture(GL_TEXTURE_2D, source_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA,
            WIDTH,
            HEIGHT,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            src_bytes.data());

        glGenTextures(1, &out_tex);
        glBindTexture(GL_TEXTURE_2D, out_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_tex, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "vertex_id location fbo incomplete");

        Source source;
        source.texture = source_tex;
        source.width = WIDTH;
        source.height = HEIGHT;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.framebuffer = fbo;
        target.texture = out_tex;
        target.width = WIDTH;
        target.height = HEIGHT;
        target.domain = {0, 0, 1, 1};

        glViewport(0, 0, WIDTH, HEIGHT);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        const auto d0 =
            pass_loc0->draw(fade_frame(0.5F, Event::Open), source, target, tint_values());
        check(static_cast<bool>(d0), d0 ? "" : d0.error());
        const auto pixels_loc0 = read_pixels();

        // Set distinctive caller state on attribute slot 1 and verify it survives draw().
        glGenBuffers(1, &caller_vbo);
        glBindBuffer(GL_ARRAY_BUFFER, caller_vbo);
        glEnableVertexAttribArray(1);
        void *const sentinel_ptr = reinterpret_cast<void *>(std::uintptr_t{16});
        glVertexAttribPointer(1, 2, GL_SHORT, GL_TRUE, 8, sentinel_ptr);
        glClear(GL_COLOR_BUFFER_BIT);
        const auto d1 =
            pass_loc1->draw(fade_frame(0.5F, Event::Open), source, target, tint_values());
        check(static_cast<bool>(d1), d1 ? "" : d1.error());
        const auto pixels_loc1 = read_pixels();
        CHECK(pixels_loc0 == pixels_loc1);

        GLint enabled = 0, size = 0, type = 0, normalized = 0, stride = 0, vbo = 0;
        void *ptr = nullptr;
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized);
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &vbo);
        glGetVertexAttribPointerv(1, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
        CHECK(enabled == GL_TRUE);
        CHECK(size == 2);
        CHECK(type == GL_SHORT);
        CHECK(normalized == GL_TRUE);
        CHECK(stride == 8);
        CHECK(static_cast<GLuint>(vbo) == caller_vbo);
        CHECK(ptr == sentinel_ptr);

        glDisableVertexAttribArray(1);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteBuffers(1, &caller_vbo);
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &out_tex);
        glDeleteTextures(1, &source_tex);
        check(glGetError() == GL_NO_ERROR, "vertex_id location test left a GL error");
    }

    // Every mesh and depth decline names its reason at the boundary that owns
    // it: the package gate refuses the mesh shapes before any GL call, and the
    // final-depth-on-default-framebuffer rule refuses at render time. The exact
    // "transform feedback" substring is pinned by declines_before_gl at the
    // prepare boundary; here the same pass is only shown to be refused.
    void run_depth_declines() {
        const Package base = depth_package();
        const auto declined = [](Package package, std::string_view reason) {
            Program program;
            std::string error;
            CHECK(!program.initialize(std::move(package), {}, error));
            CHECK(error.find(reason) != std::string::npos);
        };

        auto bad = base;
        bad.meshes[0].attributes.push_back(Attribute{});
        declined(std::move(bad), "attribute requires readable buffer");

        bad = base;
        bad.meshes[0].indices = {0, 1, 2};
        declined(std::move(bad), "indexed meshes");

        bad = base;
        bad.meshes[0].instances = 2;
        declined(std::move(bad), "instanced meshes");

        bad = base;
        bad.meshes[0].drawCountParameter = 0;
        declined(std::move(bad), "invalid mesh count parameter");

        bad = base;
        bad.passes[0].transform_feedback = true;
        {
            Program program;
            std::string error;
            CHECK(!program.initialize(std::move(bad), {}, error));
            CHECK(error.find("depth test requires a version 2 raster pass with private texture or "
                             "window lifecycle outputs") != std::string::npos);
        }

        // A final pass with depth_test cannot borrow the default framebuffer.
        Package final_depth;
        final_depth.version = 2;
        Pass present;
        present.name = "present";
        present.vertex = default_vertex();
        present.fragment =
            "layout(location = 0) out vec4 color;\nvoid main() { color = vec4(1.0); }\n";
        present.outputs = {{ResourceKind::Output}};
        present.depth_test = DepthTest::Less;
        final_depth.passes = {present};
        {
            Program program;
            Instance instance;
            std::string error;
            CHECK(program.initialize(std::move(final_depth), {}, error));
            CHECK(instance.initialize(program, WIDTH, HEIGHT, error));
            std::array<std::uint8_t, PIXEL_BYTES> texels{};
            for (unsigned i = 0; i < PIXELS; ++i) texels[i * 4 + 3] = 255;
            GLuint source_texture = 0;
            glGenTextures(1, &source_texture);
            glBindTexture(GL_TEXTURE_2D, source_texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                WIDTH,
                HEIGHT,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                texels.data());
            Source source;
            source.texture = source_texture;
            source.width = WIDTH;
            source.height = HEIGHT;
            source.uv = {0, 0, 1, 1};
            Target target;
            target.framebuffer = 0;
            target.width = WIDTH;
            target.height = HEIGHT;
            target.domain = {0, 0, 1, 1};
            CHECK(!instance.render(source, target, true, error));
            CHECK(error.find("default framebuffer") != std::string::npos);
            glDeleteTextures(1, &source_texture);
        }
        check(glGetError() == GL_NO_ERROR, "depth decline test left a GL error");
    }

    // ---- S6: end-to-end packed uint field through the public stack ----
    namespace compute = hyprimate::compute;

    bool packed_field_is_current(void *owner) noexcept {
        return eglGetCurrentContext() == *static_cast<EGLContext *>(owner);
    }
    compute::GlResolver::Proc packed_field_resolve(const char *name, void *) noexcept {
        return reinterpret_cast<compute::GlResolver::Proc>(eglGetProcAddress(name));
    }

    void run_packed_field_draws() {
        // Non-multiple prime width and odd height so physical widths (7, 14, 21, 28)
        // never align to powers of two or lane counts.
        constexpr unsigned FW = 7, FH = 3;
        constexpr std::size_t ELEMENTS = FW * FH;
        // Distinct per-element, per-lane values across all four lane widths.
        // The first four values exercise all four bytes and the lo/hi split
        // (0x00FFFFFF -> lo 0xFFFF, hi 0x00).
        constexpr std::array<std::uint32_t, 4> EDGE_CONSTANTS{
            0x01020304U, 0x80FF00AAU, 0xDEADBEEFU, 0x00FFFFFFU};
        const auto cell_value = [&](unsigned lanes, unsigned x, unsigned y, unsigned lane) {
            const std::uint32_t idx = y * FW + x;
            if (idx == 0 && lane < EDGE_CONSTANTS.size()) return EDGE_CONSTANTS[lane];
            if (idx == 1 && lanes == 1) return EDGE_CONSTANTS[1];
            if (idx == 2 && lanes == 1) return EDGE_CONSTANTS[2];
            if (idx == 3 && lanes == 1) return EDGE_CONSTANTS[3];
            return ((lanes * 0x11U + lane * 0x23U + 1U) << 24) |
                   ((y * 0x37U + x * 0x13U + lane * 0x07U) << 16) |
                   ((x * 0x29U + lane * 0x41U + lanes) << 8) |
                   ((idx * 0x1DU + lane * 0x53U + 0x0AU) & 0xFFU);
        };
        auto fill_field = [&](unsigned lanes) {
            std::vector<std::uint32_t> data(ELEMENTS * lanes);
            for (unsigned y = 0; y < FH; ++y)
                for (unsigned x = 0; x < FW; ++x)
                    for (unsigned l = 0; l < lanes; ++l)
                        data[(y * FW + x) * lanes + l] = cell_value(lanes, x, y, l);
            return data;
        };
        const auto V1 = fill_field(1);
        const auto V2 = fill_field(2);
        const auto V3 = fill_field(3);
        const auto V4 = fill_field(4);

        auto pack = [](const std::span<const std::uint32_t> values) {
            std::vector<std::byte> bytes(values.size() * 4);
            for (std::size_t i = 0; i < values.size(); ++i) {
                const std::uint32_t v = values[i];
                bytes[i * 4 + 0] = static_cast<std::byte>(v & 0xff);
                bytes[i * 4 + 1] = static_cast<std::byte>((v >> 8) & 0xff);
                bytes[i * 4 + 2] = static_cast<std::byte>((v >> 16) & 0xff);
                bytes[i * 4 + 3] = static_cast<std::byte>((v >> 24) & 0xff);
            }
            return bytes;
        };

        EglContext context{2};
        check(context.valid, "packed field EGL context");
        compute::Device device;
        const compute::GlResolver resolver{
            packed_field_resolve, packed_field_is_current, &context.context};
        check(device.initialize(resolver, compute::Backend::Auto).has_value(), "device initialize");
        auto f1 = device.allocate(compute::FieldDesc{
            compute::Type{compute::Element::Uint, 1}, compute::Domain{FW, FH, 1}});
        auto f2 = device.allocate(compute::FieldDesc{
            compute::Type{compute::Element::Uint, 2}, compute::Domain{FW, FH, 1}});
        auto f3 = device.allocate(compute::FieldDesc{
            compute::Type{compute::Element::Uint, 3}, compute::Domain{FW, FH, 1}});
        auto f4 = device.allocate(compute::FieldDesc{
            compute::Type{compute::Element::Uint, 4}, compute::Domain{FW, FH, 1}});
        check(bool(f1), f1 ? "" : f1.error());
        check(bool(f2), f2 ? "" : f2.error());
        check(bool(f3), f3 ? "" : f3.error());
        check(bool(f4), f4 ? "" : f4.error());
        check(device.upload(*f1, pack(V1)).has_value(), "upload field1");
        check(device.upload(*f2, pack(V2)).has_value(), "upload field2");
        check(device.upload(*f3, pack(V3)).has_value(), "upload field3");
        check(device.upload(*f4, pack(V4)).has_value(), "upload field4");
        auto s1 = device.sample(*f1);
        auto s2 = device.sample(*f2);
        auto s3 = device.sample(*f3);
        auto s4 = device.sample(*f4);
        check(bool(s1), s1 ? "" : s1.error());
        check(bool(s2), s2 ? "" : s2.error());
        check(bool(s3), s3 ? "" : s3.error());
        check(bool(s4), s4 ? "" : s4.error());

        Package package;
        package.version = 2;
        Field field1, field2, field3, field4;
        field1.name = "packed1";
        field1.type = compute::Type{compute::Element::Uint, 1};
        field1.domain = compute::Domain{FW, FH, 1};
        field1.lifetime = Lifetime::Persistent;
        field2 = field1;
        field2.name = "packed2";
        field2.type = compute::Type{compute::Element::Uint, 2};
        field3 = field1;
        field3.name = "packed3";
        field3.type = compute::Type{compute::Element::Uint, 3};
        field4 = field1;
        field4.name = "packed4";
        field4.type = compute::Type{compute::Element::Uint, 4};
        package.fields = {field1, field2, field3, field4};

        auto make_fragment = [&](bool swap_lanes) {
            std::string fragment =
                "layout(location = 0) out vec4 color;\nvoid main() {\n"
                "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
                "    uint a1 = texelFetch(hc_tex_packed1, p, 0).x;\n"
                "    uvec2 a2 = texelFetch(hc_tex_packed2, p, 0).xy;\n"
                "    uvec3 a3 = texelFetch(hc_tex_packed3, p, 0).xyz;\n"
                "    uvec4 a4 = texelFetch(hc_tex_packed4, p, 0);\n"
                "    bool ok = false;\n";
            for (unsigned y = 0; y < FH; ++y)
                for (unsigned x = 0; x < FW; ++x) {
                    const std::size_t e = y * FW + x;
                    const std::uint32_t l2_0 = swap_lanes ? V2[2 * e + 1] : V2[2 * e];
                    const std::uint32_t l2_1 = swap_lanes ? V2[2 * e] : V2[2 * e + 1];
                    fragment += "    if (p == ivec2(" + std::to_string(x) + ", " +
                                std::to_string(y) + ")) ok = a1 == " + std::to_string(V1[e]) +
                                "u && a2 == uvec2(" + std::to_string(l2_0) + "u, " +
                                std::to_string(l2_1) + "u) && a3 == uvec3(" +
                                std::to_string(V3[3 * e]) + "u, " + std::to_string(V3[3 * e + 1]) +
                                "u, " + std::to_string(V3[3 * e + 2]) + "u) && a4 == uvec4(" +
                                std::to_string(V4[4 * e]) + "u, " + std::to_string(V4[4 * e + 1]) +
                                "u, " + std::to_string(V4[4 * e + 2]) + "u, " +
                                std::to_string(V4[4 * e + 3]) + "u);\n";
                }
            fragment +=
                "    color = ok ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);\n}\n";
            return fragment;
        };

        GLuint output = 0, framebuffer = 0, source_texture = 0;
        glGenTextures(1, &output);
        glBindTexture(GL_TEXTURE_2D, output);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FW, FH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "fbo complete");
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        auto render_into = [&](const std::string &fragment,
                               std::array<std::uint8_t, FW * FH * 4> &out) {
            Pass pass;
            pass.name = "render";
            pass.vertex = default_vertex();
            pass.fragment = fragment;
            pass.inputs = {{"packed1", {ResourceKind::Field, 0}},
                {"packed2", {ResourceKind::Field, 1}},
                {"packed3", {ResourceKind::Field, 2}},
                {"packed4", {ResourceKind::Field, 3}}};
            pass.outputs = {{ResourceKind::Output}};
            auto pkg = package;
            pkg.passes = {pass};
            Program program;
            Instance instance;
            std::string error;
            check(program.bind_field("packed1", *s1, error), error);
            check(program.bind_field("packed2", *s2, error), error);
            check(program.bind_field("packed3", *s3, error), error);
            check(program.bind_field("packed4", *s4, error), error);
            const bool initialized = program.initialize(pkg, {}, error);
            check(initialized, error);
            const bool instance_ready = instance.initialize(program, FW, FH, error);
            check(instance_ready, error);
            Frame frame;
            frame.tick = 1;
            frame.width = FW;
            frame.height = FH;
            instance.advance(frame);
            Source source;
            source.texture = source_texture;
            source.width = 1;
            source.height = 1;
            Target target;
            target.framebuffer = framebuffer;
            target.texture = output;
            target.width = FW;
            target.height = FH;
            target.domain = {0, 0, 1, 1};
            const bool rendered = instance.render(source, target, true, error);
            check(rendered, error);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, FW, FH, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            check(glGetError() == GL_NO_ERROR, "readback");
        };

        // (a) every texel passes with the exact expected uints across uvec1/uvec2/uvec3/uvec4.
        std::array<std::uint8_t, FW * FH * 4> good{};
        render_into(make_fragment(false), good);
        for (unsigned y = 0; y < FH; ++y)
            for (unsigned x = 0; x < FW; ++x) {
                const std::size_t off = (y * FW + x) * 4;
                CHECK(good[off] == 255 && good[off + 1] == 0 && good[off + 2] == 0);
            }

        // (b) negative: a swapped lane order fails at the same texels.
        std::array<std::uint8_t, FW * FH * 4> swapped{};
        render_into(make_fragment(true), swapped);
        for (unsigned y = 0; y < FH; ++y)
            for (unsigned x = 0; x < FW; ++x) {
                const std::size_t off = (y * FW + x) * 4;
                CHECK(swapped[off] == 0 && swapped[off + 1] == 255 && swapped[off + 2] == 0);
            }

        // (c) mismatched binding is rejected by initialize with a precise error.
        {
            auto pkg = package;
            Pass pass;
            pass.name = "render";
            pass.phase = Phase::Render;
            pass.vertex = default_vertex();
            pass.fragment = "void main() {}";
            pass.inputs = {{"packed1", {ResourceKind::Field, 0}},
                {"packed2", {ResourceKind::Field, 1}},
                {"packed3", {ResourceKind::Field, 2}},
                {"packed4", {ResourceKind::Field, 3}}};
            pass.outputs = {{ResourceKind::Output}};
            pkg.passes = {pass};
            Program program;
            std::string error;
            auto wrong_desc = *s2;
            wrong_desc.desc.type.lanes = 1;
            check(program.bind_field("packed1", *s1, error), error);
            check(program.bind_field("packed2", wrong_desc, error), error);
            check(program.bind_field("packed3", *s3, error), error);
            check(program.bind_field("packed4", *s4, error), error);
            CHECK(!program.initialize(pkg, {}, error));
            CHECK(error.find("does not match the declared type and extent") != std::string::npos);
        }
        {
            auto pkg = package;
            Pass pass;
            pass.name = "render";
            pass.phase = Phase::Render;
            pass.vertex = default_vertex();
            pass.fragment = "void main() {}";
            pass.inputs = {{"packed1", {ResourceKind::Field, 0}},
                {"packed2", {ResourceKind::Field, 1}},
                {"packed3", {ResourceKind::Field, 2}},
                {"packed4", {ResourceKind::Field, 3}}};
            pass.outputs = {{ResourceKind::Output}};
            pkg.passes = {pass};
            Program program;
            std::string error;
            auto wrong_extent = *s2;
            wrong_extent.width = FW + 1;
            check(program.bind_field("packed1", *s1, error), error);
            check(program.bind_field("packed2", wrong_extent, error), error);
            check(program.bind_field("packed3", *s3, error), error);
            check(program.bind_field("packed4", *s4, error), error);
            CHECK(!program.initialize(pkg, {}, error));
            CHECK(error.find("extent or lanes do not match the declaration") != std::string::npos);
        }

        // (d) a float field in raster input position declines.
        {
            auto float_package = package;
            Field float_field;
            float_field.name = "floats";
            float_field.type = compute::Type{compute::Element::Float, 1};
            float_field.domain = compute::Domain{FW, FH, 1};
            float_field.lifetime = Lifetime::Persistent;
            float_package.fields.push_back(float_field);
            Pass pass;
            pass.name = "render";
            pass.phase = Phase::Render;
            pass.vertex = default_vertex();
            pass.fragment = "void main() {}";
            pass.inputs = {{"packed1", {ResourceKind::Field, 0}},
                {"packed2", {ResourceKind::Field, 1}},
                {"packed3", {ResourceKind::Field, 2}},
                {"packed4", {ResourceKind::Field, 3}}};
            pass.outputs = {{ResourceKind::Output}};
            float_package.passes = {pass};
            Program program;
            std::string error;
            CHECK(!program.initialize(float_package, {}, error));
            CHECK(error.find("not a packed unsigned 32-bit field") != std::string::npos);
        }

        // (e) hc_read_* bounds guard (linear and 3D) and texelFetch clamping
        // hold for every lane count (1, 2, 3, 4) without bleeding across lanes.
        {
            const std::size_t last = ELEMENTS - 1;
            const std::size_t row0_end = FW - 1;
            const std::size_t col0_end = (FH - 1) * FW;
            std::string fragment =
                "layout(location = 0) out vec4 color;\nvoid main() {\n"
                "    bool ok1 =\n"
                "        hc_read_packed1(-1) == 0u &&\n"
                "        hc_read_packed1(" +
                std::to_string(ELEMENTS) +
                ") == 0u &&\n"
                "        hc_read_packed1(ivec3(-1, 0, 0)) == 0u &&\n"
                "        hc_read_packed1(ivec3(" +
                std::to_string(FW) +
                ", 0, 0)) == 0u &&\n"
                "        hc_read_packed1(ivec3(0, " +
                std::to_string(FH) +
                ", 0)) == 0u &&\n"
                "        hc_read_packed1(ivec3(0, 0, 1)) == 0u &&\n"
                "        hc_read_packed1(0) == " +
                std::to_string(V1[0]) +
                "u &&\n"
                "        hc_read_packed1(ivec3(" +
                std::to_string(FW - 1) + ", " + std::to_string(FH - 1) +
                ", 0)) == " + std::to_string(V1[last]) +
                "u &&\n"
                "        texelFetch(hc_tex_packed1, ivec2(-3, 0), 0).x == " +
                std::to_string(V1[0]) +
                "u &&\n"
                "        texelFetch(hc_tex_packed1, ivec2(" +
                std::to_string(FW + 3) + ", 0), 0).x == " + std::to_string(V1[row0_end]) +
                "u &&\n"
                "        texelFetch(hc_tex_packed1, ivec2(0, " +
                std::to_string(FH + 2) + "), 0).x == " + std::to_string(V1[col0_end]) +
                "u;\n"
                "    bool ok2 =\n"
                "        hc_read_packed2(-1) == uvec2(0u) &&\n"
                "        hc_read_packed2(" +
                std::to_string(ELEMENTS) +
                ") == uvec2(0u) &&\n"
                "        hc_read_packed2(ivec3(-1, 0, 0)) == uvec2(0u) &&\n"
                "        hc_read_packed2(ivec3(" +
                std::to_string(FW) +
                ", 0, 0)) == uvec2(0u) &&\n"
                "        hc_read_packed2(ivec3(0, " +
                std::to_string(FH) +
                ", 0)) == uvec2(0u) &&\n"
                "        hc_read_packed2(ivec3(0, 0, 1)) == uvec2(0u) &&\n"
                "        hc_read_packed2(0) == uvec2(" +
                std::to_string(V2[0]) + "u, " + std::to_string(V2[1]) +
                "u) &&\n"
                "        hc_read_packed2(ivec3(" +
                std::to_string(FW - 1) + ", " + std::to_string(FH - 1) + ", 0)) == uvec2(" +
                std::to_string(V2[2 * last]) + "u, " + std::to_string(V2[2 * last + 1]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed2, ivec2(-3, 0), 0).xy == uvec2(" +
                std::to_string(V2[0]) + "u, " + std::to_string(V2[1]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed2, ivec2(" +
                std::to_string(FW + 3) + ", 0), 0).xy == uvec2(" +
                std::to_string(V2[2 * row0_end]) + "u, " + std::to_string(V2[2 * row0_end + 1]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed2, ivec2(0, " +
                std::to_string(FH + 2) + "), 0).xy == uvec2(" + std::to_string(V2[2 * col0_end]) +
                "u, " + std::to_string(V2[2 * col0_end + 1]) +
                "u);\n"
                "    bool ok3 =\n"
                "        hc_read_packed3(-1) == uvec3(0u) &&\n"
                "        hc_read_packed3(" +
                std::to_string(ELEMENTS) +
                ") == uvec3(0u) &&\n"
                "        hc_read_packed3(ivec3(-1, 0, 0)) == uvec3(0u) &&\n"
                "        hc_read_packed3(ivec3(" +
                std::to_string(FW) +
                ", 0, 0)) == uvec3(0u) &&\n"
                "        hc_read_packed3(ivec3(0, " +
                std::to_string(FH) +
                ", 0)) == uvec3(0u) &&\n"
                "        hc_read_packed3(ivec3(0, 0, 1)) == uvec3(0u) &&\n"
                "        hc_read_packed3(0) == uvec3(" +
                std::to_string(V3[0]) + "u, " + std::to_string(V3[1]) + "u, " +
                std::to_string(V3[2]) +
                "u) &&\n"
                "        hc_read_packed3(ivec3(" +
                std::to_string(FW - 1) + ", " + std::to_string(FH - 1) + ", 0)) == uvec3(" +
                std::to_string(V3[3 * last]) + "u, " + std::to_string(V3[3 * last + 1]) + "u, " +
                std::to_string(V3[3 * last + 2]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed3, ivec2(-3, 0), 0).xyz == uvec3(" +
                std::to_string(V3[0]) + "u, " + std::to_string(V3[1]) + "u, " +
                std::to_string(V3[2]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed3, ivec2(" +
                std::to_string(FW + 3) + ", 0), 0).xyz == uvec3(" +
                std::to_string(V3[3 * row0_end]) + "u, " + std::to_string(V3[3 * row0_end + 1]) +
                "u, " + std::to_string(V3[3 * row0_end + 2]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed3, ivec2(0, " +
                std::to_string(FH + 2) + "), 0).xyz == uvec3(" + std::to_string(V3[3 * col0_end]) +
                "u, " + std::to_string(V3[3 * col0_end + 1]) + "u, " +
                std::to_string(V3[3 * col0_end + 2]) +
                "u);\n"
                "    bool ok4 =\n"
                "        hc_read_packed4(-1) == uvec4(0u) &&\n"
                "        hc_read_packed4(" +
                std::to_string(ELEMENTS) +
                ") == uvec4(0u) &&\n"
                "        hc_read_packed4(ivec3(-1, 0, 0)) == uvec4(0u) &&\n"
                "        hc_read_packed4(ivec3(" +
                std::to_string(FW) +
                ", 0, 0)) == uvec4(0u) &&\n"
                "        hc_read_packed4(ivec3(0, " +
                std::to_string(FH) +
                ", 0)) == uvec4(0u) &&\n"
                "        hc_read_packed4(ivec3(0, 0, 1)) == uvec4(0u) &&\n"
                "        hc_read_packed4(0) == uvec4(" +
                std::to_string(V4[0]) + "u, " + std::to_string(V4[1]) + "u, " +
                std::to_string(V4[2]) + "u, " + std::to_string(V4[3]) +
                "u) &&\n"
                "        hc_read_packed4(ivec3(" +
                std::to_string(FW - 1) + ", " + std::to_string(FH - 1) + ", 0)) == uvec4(" +
                std::to_string(V4[4 * last]) + "u, " + std::to_string(V4[4 * last + 1]) + "u, " +
                std::to_string(V4[4 * last + 2]) + "u, " + std::to_string(V4[4 * last + 3]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed4, ivec2(-3, 0), 0) == uvec4(" +
                std::to_string(V4[0]) + "u, " + std::to_string(V4[1]) + "u, " +
                std::to_string(V4[2]) + "u, " + std::to_string(V4[3]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed4, ivec2(" +
                std::to_string(FW + 3) + ", 0), 0) == uvec4(" + std::to_string(V4[4 * row0_end]) +
                "u, " + std::to_string(V4[4 * row0_end + 1]) + "u, " +
                std::to_string(V4[4 * row0_end + 2]) + "u, " +
                std::to_string(V4[4 * row0_end + 3]) +
                "u) &&\n"
                "        texelFetch(hc_tex_packed4, ivec2(0, " +
                std::to_string(FH + 2) + "), 0) == uvec4(" + std::to_string(V4[4 * col0_end]) +
                "u, " + std::to_string(V4[4 * col0_end + 1]) + "u, " +
                std::to_string(V4[4 * col0_end + 2]) + "u, " +
                std::to_string(V4[4 * col0_end + 3]) +
                "u);\n"
                "    bool ok = ok1 && ok2 && ok3 && ok4;\n"
                "    color = ok ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);\n}\n";
            std::array<std::uint8_t, FW * FH * 4> out{};
            render_into(fragment, out);
            for (unsigned y = 0; y < FH; ++y)
                for (unsigned x = 0; x < FW; ++x) {
                    const std::size_t off = (y * FW + x) * 4;
                    CHECK(out[off] == 255 && out[off + 1] == 0 && out[off + 2] == 0);
                }
        }

        // (f) hc_size_<alias> carries the LOGICAL extent, never the physical one,
        // for every lane count (1, 2, 3, 4).
        {
            std::string fragment =
                "layout(location = 0) out vec4 color;\nvoid main() {\n"
                "    ivec3 want = ivec3(" +
                std::to_string(FW) + ", " + std::to_string(FH) +
                ", 1);\n"
                "    bool logical = hc_size_packed1 == want && hc_size_packed2 == want &&\n"
                "                   hc_size_packed3 == want && hc_size_packed4 == want;\n"
                "    bool physical = hc_size_packed2 == ivec3(" +
                std::to_string(2 * FW) + ", " + std::to_string(FH) +
                ", 1) ||\n"
                "                    hc_size_packed3 == ivec3(" +
                std::to_string(3 * FW) + ", " + std::to_string(FH) +
                ", 1) ||\n"
                "                    hc_size_packed4 == ivec3(" +
                std::to_string(4 * FW) + ", " + std::to_string(FH) +
                ", 1);\n"
                "    bool ok = logical && !physical;\n"
                "    color = ok ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);\n}\n";
            std::array<std::uint8_t, FW * FH * 4> out{};
            render_into(fragment, out);
            for (unsigned y = 0; y < FH; ++y)
                for (unsigned x = 0; x < FW; ++x) {
                    const std::size_t off = (y * FW + x) * 4;
                    CHECK(out[off] == 255 && out[off + 1] == 0 && out[off + 2] == 0);
                }
        }

        (void)device.release();
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &output);
        glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "packed field left a GL error");
    }

    void run_packed_field_lifetime_tests() {
        constexpr unsigned FW = 3, FH = 2;
        EglContext context{2};
        check(context.valid, "packed field lifetime EGL context");
        const compute::GlResolver resolver{
            packed_field_resolve, packed_field_is_current, &context.context};

        Package package;
        package.version = 2;
        Field field_decl;
        field_decl.name = "packed";
        field_decl.type = compute::Type{compute::Element::Uint, 1};
        field_decl.domain = compute::Domain{FW, FH, 1};
        field_decl.lifetime = Lifetime::Persistent;
        package.fields = {field_decl};
        Pass pass;
        pass.name = "render";
        pass.vertex = default_vertex();
        pass.fragment =
            "layout(location = 0) out vec4 color;\nvoid main() {\n"
            "    uint v = hc_read_packed(ivec3(0, 0, 0));\n"
            "    color = vec4(float(v & 255u) / 255.0, 0.0, 0.0, 1.0);\n}\n";
        pass.inputs = {{"packed", {ResourceKind::Field, 0}}};
        pass.outputs = {{ResourceKind::Output}};
        package.passes = {pass};

        GLuint output = 0, framebuffer = 0, source_texture = 0;
        glGenTextures(1, &output);
        glBindTexture(GL_TEXTURE_2D, output);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FW, FH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "lifetime fbo complete");
        glGenTextures(1, &source_texture);
        glBindTexture(GL_TEXTURE_2D, source_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        Source source;
        source.texture = source_texture;
        source.width = 1;
        source.height = 1;
        Target target;
        target.framebuffer = framebuffer;
        target.texture = output;
        target.width = FW;
        target.height = FH;
        target.domain = {0, 0, 1, 1};
        Frame frame;
        frame.tick = 1;
        frame.width = FW;
        frame.height = FH;

        const compute::FieldDesc desc{
            compute::Type{compute::Element::Uint, 1}, compute::Domain{FW, FH, 1}};

        {
            compute::Device device;
            check(device.initialize(resolver, compute::Backend::Auto).has_value(),
                "lifetime device initialize");

            // (a) destroyed Field before Program::initialize is declined.
            compute::SampledField expired;
            {
                auto f = device.allocate(desc);
                check(bool(f), f ? "" : f.error());
                auto s = device.sample(*f);
                check(bool(s), s ? "" : s.error());
                CHECK(s->alive());
                expired = *s;
            }
            CHECK(!expired.alive());
            {
                Program program;
                std::string error;
                CHECK(program.bind_field("packed", expired, error));
                CHECK(!program.initialize(package, {}, error));
                CHECK(error.find("expired or released") != std::string::npos);
            }

            // (b) manually constructed SampledField (no live Field lease) is declined.
            {
                compute::SampledField forged;
                forged.texture = expired.texture;
                forged.width = FW;
                forged.height = FH;
                forged.physical_width = FW;
                forged.lanes = 1;
                forged.desc = desc;
                CHECK(!forged.alive());
                Program program;
                std::string error;
                CHECK(program.bind_field("packed", forged, error));
                CHECK(!program.initialize(package, {}, error));
                CHECK(error.find("expired or released") != std::string::npos);
            }

            // (c) Field destroyed between Program::initialize and Instance::initialize.
            {
                Program program;
                Instance instance;
                std::string error;
                {
                    auto f = device.allocate(desc);
                    check(bool(f), f ? "" : f.error());
                    auto s = device.sample(*f);
                    check(bool(s), s ? "" : s.error());
                    CHECK(program.bind_field("packed", *s, error));
                    CHECK(program.initialize(package, {}, error));
                }
                CHECK(!instance.initialize(program, FW, FH, error));
                CHECK(error.find("expired or released") != std::string::npos);
            }

            // (d) Field reallocated (same size -> pool hit reusing the exact GL texture name)
            // invalidates render on a live Program/Instance.
            {
                auto f = device.allocate(desc);
                check(bool(f), f ? "" : f.error());
                auto s = device.sample(*f);
                check(bool(s), s ? "" : s.error());
                const unsigned original_texture = s->texture;
                Program program;
                Instance instance;
                std::string error;
                CHECK(program.bind_field("packed", *s, error));
                CHECK(program.initialize(package, {}, error));
                CHECK(instance.initialize(program, FW, FH, error));
                instance.advance(frame);
                CHECK(instance.render(source, target, true, error));

                // Release *f into the pool and immediately reallocate the same descriptor so
                // the pool hands back the exact same GL texture name to a new Field lease.
                *f = compute::Field{};
                auto f_reused = device.allocate(desc);
                check(bool(f_reused), f_reused ? "" : f_reused.error());
                auto s_reused = device.sample(*f_reused);
                check(bool(s_reused), s_reused ? "" : s_reused.error());
                CHECK(s_reused->texture == original_texture);
                CHECK(device.owns_texture(original_texture));
                CHECK(!s->alive());
                CHECK(!instance.render(source, target, true, error));
                CHECK(error.find("expired or released") != std::string::npos);
            }

            // (e) Field abandoned before render is declined.
            {
                auto f = device.allocate(desc);
                check(bool(f), f ? "" : f.error());
                auto s = device.sample(*f);
                check(bool(s), s ? "" : s.error());
                Program program;
                Instance instance;
                std::string error;
                CHECK(program.bind_field("packed", *s, error));
                CHECK(program.initialize(package, {}, error));
                CHECK(instance.initialize(program, FW, FH, error));
                f->abandon();
                CHECK(!s->alive());
                CHECK(!instance.render(source, target, true, error));
                CHECK(error.find("expired or released") != std::string::npos);
            }

            (void)device.release();
        }

        // (f) Device released while Field C++ object is still in scope declines render.
        {
            compute::Device device;
            check(device.initialize(resolver, compute::Backend::Auto).has_value(),
                "lifetime device release initialize");
            auto f = device.allocate(desc);
            check(bool(f), f ? "" : f.error());
            auto s = device.sample(*f);
            check(bool(s), s ? "" : s.error());
            Program program;
            Instance instance;
            std::string error;
            CHECK(program.bind_field("packed", *s, error));
            CHECK(program.initialize(package, {}, error));
            CHECK(instance.initialize(program, FW, FH, error));
            check(device.release().has_value(), "device release");
            CHECK(!s->alive());
            CHECK(!instance.render(source, target, true, error));
            CHECK(error.find("expired or released") != std::string::npos);
        }

        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &output);
        glDeleteTextures(1, &source_texture);
        check(glGetError() == GL_NO_ERROR, "packed field lifetime left a GL error");
    }

    // ---- authored-effect parity: the GLES 3.0 runtime is the reference ----

    // "depth" is last: the diffusion-vs-fade divergence checks below index
    // rendered[0] and rendered[2], which stay put. Its 16- vs 24-bit depth
    // ordering needs no per-effect tolerance: the authored panels sit at
    // +-|progress - 0.5|, whose separation is at least 1/16 of the depth range
    // at every parity tick except the exact tie at progress 0.5, where both
    // paths resolve the same Less rejection.
    constexpr std::array<const char *, 6> PARITY_EFFECTS{
        "fade", "motion", "diffusion", "private-blend", "wallpaper", "depth"};
    constexpr unsigned PARITY_SIZE = 32, PARITY_TICKS = 8;
    constexpr std::size_t PARITY_FRAME_BYTES = std::size_t{PARITY_SIZE} * PARITY_SIZE * 4;

    // Renders one authored effect for several committed ticks into a private
    // framebuffer and returns every tick's pixels. The source is half
    // transparent so alpha-dependent effects (diffusion glow) are visible.
    std::vector<std::uint8_t> render_effect_frames(const std::string &manifest) {
        const auto package = load_package(manifest);
        if (!package) throw std::runtime_error(manifest + ": " + package.error());
        const auto values = parameter_values(*package);
        if (!values) throw std::runtime_error(manifest + ": " + values.error());
        Program program;
        std::string error;
        const bool program_ready = program.initialize(*package, *values, error, eglGetProcAddress);
        check(program_ready, manifest + ": " + error);
        Instance instance;
        const bool instance_ready = instance.initialize(program, PARITY_SIZE, PARITY_SIZE, error);
        check(instance_ready, manifest + ": " + error);

        std::vector<std::uint8_t> texels(PARITY_FRAME_BYTES);
        for (unsigned y = 0; y < PARITY_SIZE; ++y)
            for (unsigned x = 0; x < PARITY_SIZE; ++x) {
                const auto offset = (y * PARITY_SIZE + x) * 4;
                texels[offset] = static_cast<std::uint8_t>(x * 8);
                texels[offset + 1] = static_cast<std::uint8_t>(y * 8);
                texels[offset + 2] = static_cast<std::uint8_t>((x ^ y) * 8);
                texels[offset + 3] = x < PARITY_SIZE / 2 ? 0 : 255;
            }
        std::array<GLuint, 2> textures{};
        glGenTextures(2, textures.data());
        for (unsigned i = 0; i < 2; ++i) {
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                PARITY_SIZE,
                PARITY_SIZE,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                i == 0 ? texels.data() : nullptr);
        }
        GLuint framebuffer = 0;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "parity framebuffer is incomplete");
        Source source;
        source.texture = textures[0];
        source.width = source.height = PARITY_SIZE;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.framebuffer = framebuffer;
        target.texture = textures[1];
        target.width = target.height = PARITY_SIZE;
        target.domain = {0, 0, 1, 1};

        std::vector<std::uint8_t> frames;
        frames.reserve(PARITY_FRAME_BYTES * PARITY_TICKS);
        std::vector<std::uint8_t> pixels(PARITY_FRAME_BYTES);
        for (unsigned tick = 1; tick <= PARITY_TICKS; ++tick) {
            Frame frame;
            frame.tick = tick;
            frame.width = frame.height = PARITY_SIZE;
            frame.delta = 1.0F / 60.0F;
            frame.elapsed = static_cast<float>(tick) / 60.0F;
            frame.duration = 1.0F;
            frame.progress = static_cast<float>(tick) / PARITY_TICKS;
            instance.advance(frame);
            const bool drawn = instance.render(source, target, true, error);
            check(drawn, manifest + " tick " + std::to_string(tick) + ": " + error);
            glReadPixels(0, 0, PARITY_SIZE, PARITY_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            frames.insert(frames.end(), pixels.begin(), pixels.end());
        }
        check(glGetError() == GL_NO_ERROR, manifest + " left a GL error");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(2, textures.data());
        return frames;
    }

    // Renders the real authored examples/shaders/wasm-window-compute/reveal.frag
    // (driven by advance.glsl on GLES 3.0, and by an uploaded packed uvec2 field
    // with the identical integer progression on GLES 2.0) for PARITY_TICKS ticks.
    std::vector<std::uint8_t> render_packed_reveal_frames(
        const std::filesystem::path &repo_root, bool es2, EGLContext egl_context) {
        constexpr unsigned GRID = 64;
        constexpr int FRONT = 400;
        constexpr int SEED_OFFSET = 7;
        const auto example_dir = repo_root / "examples" / "shaders" / "wasm-window-compute";
        const auto read_text = [](const std::filesystem::path &path) {
            std::ifstream in(path);
            check(static_cast<bool>(in), "cannot open authored shader " + path.string());
            return std::string{
                std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        const std::string reveal_frag = read_text(example_dir / "reveal.frag");
        const std::string advance_glsl = read_text(example_dir / "advance.glsl");

        std::vector<std::uint8_t> texels(PARITY_FRAME_BYTES);
        for (unsigned y = 0; y < PARITY_SIZE; ++y)
            for (unsigned x = 0; x < PARITY_SIZE; ++x) {
                const auto offset = (y * PARITY_SIZE + x) * 4;
                texels[offset] = static_cast<std::uint8_t>(x * 8);
                texels[offset + 1] = static_cast<std::uint8_t>(y * 8);
                texels[offset + 2] = static_cast<std::uint8_t>((x ^ y) * 8);
                texels[offset + 3] = 255;
            }
        std::array<GLuint, 2> textures{};
        glGenTextures(2, textures.data());
        for (unsigned i = 0; i < 2; ++i) {
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                PARITY_SIZE,
                PARITY_SIZE,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                i == 0 ? texels.data() : nullptr);
        }
        GLuint framebuffer = 0;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "packed reveal parity framebuffer is incomplete");
        Source source;
        source.texture = textures[0];
        source.width = source.height = PARITY_SIZE;
        source.uv = {0, 0, 1, 1};
        Target target;
        target.framebuffer = framebuffer;
        target.texture = textures[1];
        target.width = target.height = PARITY_SIZE;
        target.domain = {0, 0, 1, 1};

        std::vector<std::uint8_t> frames;
        frames.reserve(PARITY_FRAME_BYTES * PARITY_TICKS);
        std::vector<std::uint8_t> pixels(PARITY_FRAME_BYTES);
        std::string error;

        if (!es2) {
            Package pkg;
            pkg.version = 2;
            Parameter front_param;
            front_param.name = "front";
            front_param.initial.type = ValueType::Int;
            front_param.initial.integer = FRONT;
            Parameter seed_param;
            seed_param.name = "seed_offset";
            seed_param.initial.type = ValueType::Int;
            seed_param.initial.integer = SEED_OFFSET;
            pkg.parameters = {front_param, seed_param};
            Field veil;
            veil.name = "veil";
            veil.type = compute::Type{compute::Element::Uint, 2};
            veil.domain = compute::Domain{GRID, GRID, 1};
            veil.ping_pong = true;
            veil.lifetime = Lifetime::Persistent;
            pkg.fields = {veil};
            Pass adv;
            adv.name = "advance_aperture";
            adv.phase = Phase::Update;
            adv.compute = true;
            adv.clear = false;
            adv.kernel = advance_glsl;
            adv.inputs = {{"history", {ResourceKind::Field, 0, Side::Read}}};
            adv.outputs = {{ResourceKind::Field, 0, Side::Write}};
            Pass rev;
            rev.name = "reveal";
            rev.phase = Phase::Render;
            rev.vertex = default_vertex();
            rev.fragment = reveal_frag;
            rev.inputs = {{"mask", {ResourceKind::Field, 0, Side::Read}}};
            rev.outputs = {{ResourceKind::Output}};
            pkg.passes = {adv, rev};

            const auto values = parameter_values(pkg);
            check(bool(values), values ? "" : values.error());
            const compute::GlResolver compute_resolver{
                packed_field_resolve, packed_field_is_current, &egl_context};
            Program program;
            const bool program_ready =
                program.initialize(pkg, *values, error, eglGetProcAddress, compute_resolver);
            check(program_ready, "ES3 packed reveal program: " + error);
            Instance instance;
            const bool instance_ready =
                instance.initialize(program, PARITY_SIZE, PARITY_SIZE, error);
            check(instance_ready, "ES3 packed reveal instance: " + error);
            for (unsigned tick = 1; tick <= PARITY_TICKS; ++tick) {
                Frame frame;
                frame.tick = tick;
                frame.width = frame.height = PARITY_SIZE;
                frame.delta = 1.0F / 60.0F;
                frame.elapsed = static_cast<float>(tick) / 60.0F;
                frame.duration = 1.0F;
                frame.progress = static_cast<float>(tick) / PARITY_TICKS;
                instance.advance(frame);
                check(instance.render(source, target, true, error),
                    "ES3 packed reveal tick " + std::to_string(tick) + ": " + error);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(
                    0, 0, PARITY_SIZE, PARITY_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                frames.insert(frames.end(), pixels.begin(), pixels.end());
            }
        } else {
            compute::Device device;
            const compute::GlResolver resolver{
                packed_field_resolve, packed_field_is_current, &egl_context};
            check(device.initialize(resolver, compute::Backend::Auto).has_value(),
                "ES2 packed reveal device initialize");
            auto veil_field = device.allocate(compute::FieldDesc{
                compute::Type{compute::Element::Uint, 2}, compute::Domain{GRID, GRID, 1}});
            check(bool(veil_field), veil_field ? "" : veil_field.error());
            auto sampled = device.sample(*veil_field);
            check(bool(sampled), sampled ? "" : sampled.error());

            Package pkg;
            pkg.version = 2;
            Field mask;
            mask.name = "mask";
            mask.type = compute::Type{compute::Element::Uint, 2};
            mask.domain = compute::Domain{GRID, GRID, 1};
            mask.lifetime = Lifetime::Persistent;
            pkg.fields = {mask};
            Pass rev;
            rev.name = "reveal";
            rev.phase = Phase::Render;
            rev.vertex = default_vertex();
            rev.fragment = reveal_frag;
            rev.inputs = {{"mask", {ResourceKind::Field, 0}}};
            rev.outputs = {{ResourceKind::Output}};
            pkg.passes = {rev};

            Program program;
            check(program.bind_field("mask", *sampled, error),
                "ES2 packed reveal bind_field: " + error);
            check(program.initialize(pkg, {}, error), "ES2 packed reveal program: " + error);
            Instance instance;
            check(instance.initialize(program, PARITY_SIZE, PARITY_SIZE, error),
                "ES2 packed reveal instance: " + error);

            std::vector<std::uint32_t> state(GRID * GRID * 2, 0U);
            std::vector<std::byte> bytes(state.size() * 4);
            for (unsigned tick = 1; tick <= PARITY_TICKS; ++tick) {
                for (unsigned y = 0; y < GRID; ++y)
                    for (unsigned x = 0; x < GRID; ++x) {
                        const std::size_t idx = (y * GRID + x) * 2;
                        std::uint32_t jitter = state[idx + 1];
                        if (jitter == 0U)
                            jitter =
                                1U +
                                ((x * 17U + y * 23U + static_cast<unsigned>(SEED_OFFSET)) % 13U);
                        const int edge = static_cast<int>(x) * 12 + static_cast<int>(y) * 2 +
                                         static_cast<int>(jitter) * 2;
                        const std::uint32_t goal =
                            static_cast<std::uint32_t>(std::clamp((FRONT - edge) * 6, 0, 255));
                        state[idx] = std::min(goal, state[idx] + 40U);
                        state[idx + 1] = jitter;
                    }
                for (std::size_t i = 0; i < state.size(); ++i) {
                    const std::uint32_t v = state[i];
                    bytes[i * 4 + 0] = static_cast<std::byte>(v & 0xff);
                    bytes[i * 4 + 1] = static_cast<std::byte>((v >> 8) & 0xff);
                    bytes[i * 4 + 2] = static_cast<std::byte>((v >> 16) & 0xff);
                    bytes[i * 4 + 3] = static_cast<std::byte>((v >> 24) & 0xff);
                }
                check(device.upload(*veil_field, bytes).has_value(), "ES2 packed reveal upload");
                Frame frame;
                frame.tick = tick;
                frame.width = frame.height = PARITY_SIZE;
                frame.delta = 1.0F / 60.0F;
                frame.elapsed = static_cast<float>(tick) / 60.0F;
                frame.duration = 1.0F;
                frame.progress = static_cast<float>(tick) / PARITY_TICKS;
                instance.advance(frame);
                check(instance.render(source, target, true, error),
                    "ES2 packed reveal tick " + std::to_string(tick) + ": " + error);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(
                    0, 0, PARITY_SIZE, PARITY_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                frames.insert(frames.end(), pixels.begin(), pixels.end());
            }
            instance.release();
            program.release();
            *veil_field = compute::Field{};
            (void)device.release();
        }
        check(glGetError() == GL_NO_ERROR, "packed reveal left a GL error");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(2, textures.data());
        return frames;
    }

    int parity_reference(const std::filesystem::path &effects, const std::string &output) {
        EglContext context{3};
        if (!context.valid) return 77;
        const char *const version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        if (!version || !std::string_view{version}.starts_with("OpenGL ES 3.")) return 77;
        // Program::bind_field is GLES 2.0-only and must decline on GLES 3.0+.
        {
            Program program;
            std::string error;
            const compute::SampledField dummy{};
            check(!program.bind_field("packed", dummy, error),
                "Program::bind_field must decline on GLES 3.0+");
            check(error.find("only supported on GLES 2.0 contexts") != std::string::npos,
                "unexpected ES3 bind_field error: " + error);
        }
        {
            // Also verify Program::initialize on ES3 declines if a field binding was queued
            // while no GL context was current.
            const EGLDisplay display = eglGetCurrentDisplay();
            const EGLSurface draw_surface = eglGetCurrentSurface(EGL_DRAW);
            const EGLSurface read_surface = eglGetCurrentSurface(EGL_READ);
            const EGLContext saved_context = eglGetCurrentContext();
            check(
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE,
                "unbind ES3 context");
            Program program;
            std::string error;
            const compute::SampledField dummy{};
            check(program.bind_field("packed", dummy, error),
                "bind_field without a current context should queue");
            check(eglMakeCurrent(display, draw_surface, read_surface, saved_context) == EGL_TRUE,
                "restore ES3 context");
            const auto fade = load_package((effects / "fade" / "effect.json").string());
            check(bool(fade), fade ? "" : fade.error());
            const auto fade_values = parameter_values(*fade);
            check(bool(fade_values), fade_values ? "" : fade_values.error());
            check(!program.initialize(*fade, *fade_values, error, eglGetProcAddress),
                "ES3 Program::initialize must decline queued field bindings");
            check(error.find("only supported on GLES 2.0 contexts") != std::string::npos,
                "unexpected ES3 initialize error: " + error);
        }
        std::vector<std::uint8_t> reference;
        for (const char *effect : PARITY_EFFECTS) {
            const auto frames = render_effect_frames((effects / effect / "effect.json").string());
            reference.insert(reference.end(), frames.begin(), frames.end());
        }
        {
            const auto reveal_frames =
                render_packed_reveal_frames(effects.parent_path(), false, context.context);
            reference.insert(reference.end(), reveal_frames.begin(), reveal_frames.end());
        }
        std::ofstream file(output, std::ios::binary);
        file.write(reinterpret_cast<const char *>(reference.data()),
            static_cast<std::streamsize>(reference.size()));
        check(static_cast<bool>(file), "cannot write the parity reference " + output);
        return EXIT_SUCCESS;
    }

    int parity_check(const std::filesystem::path &effects, const std::string &reference_path) {
        EglContext context{2};
        if (!context.valid) return 77;
        const char *const version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        if (!version || !std::string_view{version}.starts_with("OpenGL ES 2.")) return 77;
        std::ifstream file(reference_path, std::ios::binary);
        const std::vector<std::uint8_t> reference{
            std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        check(reference.size() == (PARITY_EFFECTS.size() + 1) * PARITY_FRAME_BYTES * PARITY_TICKS,
            "the GLES 3.0 parity reference is missing or truncated");
        std::size_t offset = 0;
        std::vector<std::vector<std::uint8_t>> rendered;
        for (const char *effect : PARITY_EFFECTS) {
            const auto frames = render_effect_frames((effects / effect / "effect.json").string());
            int worst = 0;
            for (std::size_t i = 0; i < frames.size(); ++i)
                worst = std::max(worst, std::abs(int{frames[i]} - int{reference[offset + i]}));
            // The same Mesa rasterizer executes both paths; one LSB is the
            // slack for ESSL 1.00 lowering, anything more is a real divergence.
            check(worst <= 1,
                std::string{effect} + ": GLES 2.0 output differs from the GLES 3.0 reference by " +
                    std::to_string(worst) + " LSB");
            offset += frames.size();
            rendered.push_back(frames);
        }
        // Diffusion must actually evolve: its state advances between ticks and
        // its glow differs from the plain fade of the same source.
        const auto &fade = rendered[0];
        const auto &diffusion = rendered[2];
        CHECK(!std::equal(diffusion.begin(),
            diffusion.begin() + PARITY_FRAME_BYTES,
            diffusion.end() - PARITY_FRAME_BYTES));
        CHECK(diffusion != fade);
        // A vacuous agreement of all-black frames proves nothing.
        for (std::size_t effect = 0; effect < rendered.size(); ++effect) {
            bool visible = false;
            for (std::size_t i = 0; i < rendered[effect].size(); ++i)
                visible = visible || (i % 4 != 3 && rendered[effect][i] != 0);
            check(visible, std::string{PARITY_EFFECTS[effect]} + " rendered only black");
        }
        // Authored wasm-window-compute/reveal.frag reading a packed uvec2 field
        // on the GLES 2.0 path must match the GLES 3.0 compute+raster reference.
        {
            const auto reveal_frames =
                render_packed_reveal_frames(effects.parent_path(), true, context.context);
            int worst = 0;
            for (std::size_t i = 0; i < reveal_frames.size(); ++i)
                worst =
                    std::max(worst, std::abs(int{reveal_frames[i]} - int{reference[offset + i]}));
            check(worst <= 1,
                "wasm-window-compute/reveal.frag: GLES 2.0 packed-field output differs from the "
                "GLES 3.0 reference by " +
                    std::to_string(worst) + " LSB");
            CHECK(!std::equal(reveal_frames.begin(),
                reveal_frames.begin() + PARITY_FRAME_BYTES,
                reveal_frames.end() - PARITY_FRAME_BYTES));
            bool visible = false;
            for (std::size_t i = 0; i < reveal_frames.size(); ++i)
                visible = visible || (i % 4 != 3 && reveal_frames[i] != 0);
            check(visible, "wasm-window-compute/reveal.frag rendered only black");
        }
        return EXIT_SUCCESS;
    }

    int runtime_tests(const char *manifest, const char *sidecar_path, bool require_split) {
        EglContext context{2};
        if (!context.valid) return 77;
        // Real-context tests report the driver version so a harness can tell a
        // genuine GLES 2.0 result from a fallback skip.
        const char *const gl_version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        std::cerr << "GL_VERSION: " << (gl_version ? gl_version : "?") << '\n';
        if (!gl_version || !std::string_view{gl_version}.starts_with("OpenGL ES 2.")) return 77;
        const auto caps = hyprimate::gl::current_gles2_capabilities();
        if (!caps.gles2_admitted) return 77;

        const auto package = load_package(manifest);
        if (!package) {
            std::cerr << "package load failed: " << package.error() << '\n';
            return EXIT_FAILURE;
        }
        if (package->passes.size() != 1) {
            std::cerr << "the fade manifest must have one pass\n";
            return EXIT_FAILURE;
        }
        const Pass &pass = package->passes[0];
        if (pass.name != "render") {
            std::cerr << "the fade pass must be named render\n";
            return EXIT_FAILURE;
        }
        const RasterSources sources = raster_sources(*package, pass);

        // Translate the authored ESSL 300 es pair through the CTest-built sidecar.
        Gles2SidecarLoader loader(sidecar_path[0] ? sidecar_path : std::string{});
        Gles2SidecarSourceRequest request;
        request.vertex_source = sources.vertex;
        request.fragment_source = sources.fragment;
        request.pass = pass.name;
        request.vertex_label = "vertex";
        request.fragment_label = "fragment";
        request.is_es = caps.is_es;
        request.major_version = caps.major_version;
        request.minor_version = caps.minor_version;
        request.fragment_highp_float = caps.fragment_highp_float;
        request.vertex_uint32_prelude_supported = caps.vertex_uint32_prelude_supported;
        request.fragment_uint32_prelude_supported = caps.fragment_uint32_prelude_supported;
        request.standard_derivatives_available = caps.standard_derivatives.available;
        request.shader_texture_lod_available = caps.shader_texture_lod.available;
        request.draw_buffers_available = caps.draw_buffers.available;
        const auto [vertex, fragment] = loader.translate_sources(request);
        if (!vertex.admitted() || !fragment.admitted()) {
            std::cerr << "sidecar decline: " << vertex.reason << '\n';
            return EXIT_FAILURE;
        }
        run_fade_draws(caps, *package, pass, vertex, fragment);
        run_vertex_id_location_test(caps, *package, pass, vertex, fragment);
        run_mrt_draws(caps, require_split);
        run_ping_pong_draws();
        run_depth_draws(caps);
        run_p0_depth_regressions();
        run_depth_declines();
        run_packed_field_draws();
        run_packed_field_lifetime_tests();
        return EXIT_SUCCESS;
    }
}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::cerr << "usage: gles2-raster-execution-tests <effect.json> [sidecar-library]\n";
        return EXIT_FAILURE;
    }
    int status = EXIT_SUCCESS;
    const auto flag_value = [&](std::string_view flag) -> const char * {
        for (int i = 2; i + 1 < argc; ++i)
            if (std::string_view{argv[i]} == flag) return argv[i + 1];
        return nullptr;
    };
    const auto effects_directory = std::filesystem::path(argv[1]).parent_path().parent_path();
    try {
        if (const char *output = flag_value("--parity-reference"))
            return parity_reference(effects_directory, output);
        if (const char *reference = flag_value("--parity")) {
            const int result = parity_check(effects_directory, reference);
            return g_failures != 0 ? EXIT_FAILURE : result;
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    try {
        declines_before_gl();
        declines_packed_field_bindings();
        status = runtime_tests(argv[1],
            argc > 2 ? argv[2] : "",
            std::ranges::any_of(std::span(argv, argc),
                [](const char *arg) { return std::string_view{arg} == "--require-mrt-split"; }));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        status = EXIT_FAILURE;
    }
    if (g_failures != 0) return EXIT_FAILURE;
    return status;
}
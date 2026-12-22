#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include "gl/Gles2Capabilities.hpp"
#include "shader/Gles2Runtime.hpp"

namespace {
    using hyprimate::gl::Gles2Capabilities;
    using hyprimate::shader::admit_gles2_package;
    using hyprimate::shader::Gles2PackageShader;
    using hyprimate::shader::Gles2Stage;

    void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_shader(
        const char *source, EShLanguage language) {
        glslang::TShader shader{language};
        shader.setStrings(&source, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 310);
        shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        shader.setAutoMapLocations(true);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(shader.getInfoLog());
        const auto *intermediate = shader.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce shader SPIR-V");
        std::vector<std::uint32_t> words;
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    // A fully capable GLES 2.0 snapshot: fragment highp present and every
    // extension the capability model tracks advertised and available.
    [[nodiscard]] Gles2Capabilities capable_snapshot() {
        Gles2Capabilities caps;
        caps.is_es = true;
        caps.major_version = 2;
        caps.minor_version = 0;
        caps.fragment_highp_float = true;
        caps.gles2_admitted = true;
        caps.max_vertex_texture_image_units = 16;
        caps.vertex_array_object = {true, true};
        caps.element_index_uint = {true, true};
        caps.instanced_arrays = {true, true};
        caps.texture_half_float = {true, true};
        caps.color_buffer_half_float = {true, true};
        caps.standard_derivatives = {true, true};
        caps.shader_texture_lod = {true, true};
        caps.draw_buffers = {true, true};
        return caps;
    }

    constexpr const char *K_VERTEX_SOURCE = R"(#version 310 es
layout(location = 0) in vec2 position;
uniform float gain;
void main() { gl_Position = vec4(position * gain, 0.0, 1.0); }
)";

    constexpr const char *K_SIMPLE_FRAGMENT = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0); }
)";

    constexpr const char *K_DERIVATIVE_FRAGMENT = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(dFdx(gl_FragCoord.x), dFdy(gl_FragCoord.y), fwidth(gl_FragCoord.x), 1.0); }
)";

    constexpr const char *K_MRT_FRAGMENT = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
void main() { first = vec4(1.0); second = vec4(0.0, 1.0, 0.0, 1.0); }
)";

    constexpr const char *K_INTEGER_SAMPLER_FRAGMENT = R"(#version 310 es
precision highp float;
precision highp int;
uniform highp isampler2D signed_tex;
layout(location = 0) out vec4 color;
void main() { color = vec4(texelFetch(signed_tex, ivec2(0), 0)); }
)";

    void supported_package_admitted() {
        const auto caps = capable_snapshot();
        const std::vector<std::uint32_t> vertexSpirv =
            compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        const std::vector<std::uint32_t> fragmentSpirv =
            compile_shader(K_DERIVATIVE_FRAGMENT, EShLangFragment);
        const std::vector<Gles2PackageShader> package = {
            {"scene", "scene.vert", Gles2Stage::Vertex, vertexSpirv},
            {"scene", "scene.frag", Gles2Stage::Fragment, fragmentSpirv},
        };
        const auto admitted = admit_gles2_package(package, caps);
        check(static_cast<bool>(admitted), admitted ? "" : admitted.error());
        check(admitted->size() == 2, "both stages of the package are admitted");
        check((*admitted)[0].pass == "scene" && (*admitted)[0].source == "scene.vert" &&
                  (*admitted)[0].stage == Gles2Stage::Vertex,
            "admitted stages retain their pass, source, and stage identity");
        check((*admitted)[0].translation.source.starts_with("#version 100"),
            "admitted translation is ESSL 1.00");
        const auto &fragment = (*admitted)[1];
        check(fragment.stage == Gles2Stage::Fragment, "fragment stage is admitted");
        check(std::find(fragment.translation.required_extensions.begin(),
                  fragment.translation.required_extensions.end(),
                  "GL_OES_standard_derivatives") != fragment.translation.required_extensions.end(),
            "the derivative requirement travels with the admitted translation");
    }

    void missing_extension_declined() {
        const std::vector<std::uint32_t> derivativeSpirv =
            compile_shader(K_DERIVATIVE_FRAGMENT, EShLangFragment);
        {
            auto caps = capable_snapshot();
            caps.standard_derivatives = {false, false};
            const std::vector<Gles2PackageShader> package = {
                {"scene", "scene.frag", Gles2Stage::Fragment, derivativeSpirv},
            };
            const auto declined = admit_gles2_package(package, caps);
            check(!declined, "an unavailable derivative extension declines the package");
            check(declined.error() ==
                      "pass 'scene' fragment 'scene.frag': "
                      "missing extension GL_OES_standard_derivatives",
                "the decline names the missing extension exactly");
        }
        {
            auto caps = capable_snapshot();
            caps.draw_buffers = {false, false};
            const std::vector<std::uint32_t> mrtSpirv =
                compile_shader(K_MRT_FRAGMENT, EShLangFragment);
            const std::vector<Gles2PackageShader> package = {
                {"scene", "scene.frag", Gles2Stage::Fragment, mrtSpirv},
            };
            const auto declined = admit_gles2_package(package, caps);
            check(!declined, "multiple outputs without draw buffers decline the package");
            check(declined.error() ==
                      "pass 'scene' fragment 'scene.frag': missing extension GL_EXT_draw_buffers",
                "the MRT decline names GL_EXT_draw_buffers exactly");
        }
    }

    void missing_fragment_highp_declined() {
        auto caps = capable_snapshot();
        caps.fragment_highp_float = false;
        const std::vector<std::uint32_t> fragmentSpirv =
            compile_shader(K_SIMPLE_FRAGMENT, EShLangFragment);
        const std::vector<std::uint32_t> vertexSpirv =
            compile_shader(K_VERTEX_SOURCE, EShLangVertex);

        const std::vector<Gles2PackageShader> package = {
            {"shade", "shade.frag", Gles2Stage::Fragment, fragmentSpirv},
        };
        const auto declined = admit_gles2_package(package, caps);
        check(!declined, "a fragment stage without context highp declines the package");
        check(declined.error() ==
                  "pass 'shade' fragment 'shade.frag': fragment highp float is unsupported "
                  "(GL_FRAGMENT_PRECISION_HIGH / glGetShaderPrecisionFormat)",
            "the decline names the highp mechanism exactly");

        const std::vector<Gles2PackageShader> vertexOnly = {
            {"shade", "shade.vert", Gles2Stage::Vertex, vertexSpirv},
        };
        const auto admitted = admit_gles2_package(vertexOnly, caps);
        check(static_cast<bool>(admitted), "a vertex-only package does not need fragment highp");
    }

    void unsupported_shader_declined() {
        const auto caps = capable_snapshot();
        const std::vector<std::uint32_t> fragmentSpirv =
            compile_shader(K_INTEGER_SAMPLER_FRAGMENT, EShLangFragment);
        const std::vector<Gles2PackageShader> package = {
            {"shade", "shade.frag", Gles2Stage::Fragment, fragmentSpirv},
        };
        const auto declined = admit_gles2_package(package, caps);
        check(!declined, "an untranslatable shader declines the package");
        const std::string &reason = declined.error();
        check(reason.starts_with("pass 'shade' fragment 'shade.frag': "),
            "the decline names the pass, stage, and source");
        check(reason.find("texelFetch") != std::string::npos &&
                  reason.find("signed_tex") != std::string::npos,
            "the decline carries the translator diagnostic for the unsupported construct");
    }

    void non_es2_context_declined() {
        const Gles2Capabilities caps;  // Default: not an OpenGL ES 2.0 context.
        const std::vector<std::uint32_t> vertexSpirv =
            compile_shader(K_VERTEX_SOURCE, EShLangVertex);
        const std::vector<Gles2PackageShader> package = {
            {"shade", "shade.vert", Gles2Stage::Vertex, vertexSpirv},
        };
        const auto declined = admit_gles2_package(package, caps);
        check(!declined, "a non-ES2 context never admits a package");
        check(declined.error() == "context is not an OpenGL ES 2.0 context",
            "the context decline is exact");
    }
}  // namespace

int main() {
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        supported_package_admitted();
        missing_extension_declined();
        missing_fragment_highp_declined();
        unsupported_shader_declined();
        non_es2_context_declined();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}
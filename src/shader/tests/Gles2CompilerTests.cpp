#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include "shader/Gles2Compiler.hpp"

namespace {
    [[nodiscard]] std::vector<std::uint32_t> compile_program(
        const char *vertex_source, const char *fragment_source) {
        glslang::TShader vertex{EShLangVertex};
        glslang::TShader fragment{EShLangFragment};
        const char *vertex_text = vertex_source;
        const char *fragment_text = fragment_source;
        vertex.setStrings(&vertex_text, 1);
        fragment.setStrings(&fragment_text, 1);
        for (auto *shader : {&vertex, &fragment}) {
            shader->setEnvInput(glslang::EShSourceGlsl,
                shader == &vertex ? EShLangVertex : EShLangFragment,
                glslang::EShClientOpenGL,
                310);
            shader->setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
            shader->setAutoMapLocations(true);
            shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
            if (!shader->parse(
                    GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
                throw std::runtime_error(shader->getInfoLog());
        }

        glslang::TProgram program;
        program.addShader(&vertex);
        program.addShader(&fragment);
        if (!program.link(EShMsgSpvRules)) throw std::runtime_error(program.getInfoLog());

        std::vector<std::uint32_t> words;
        const auto *intermediate = program.getIntermediate(EShLangVertex);
        if (!intermediate) throw std::runtime_error("glslang did not produce vertex SPIR-V");
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    [[nodiscard]] std::vector<std::uint32_t> compile_fragment(const char *fragment_source) {
        glslang::TShader fragment{EShLangFragment};
        const char *text = fragment_source;
        fragment.setStrings(&text, 1);
        fragment.setEnvInput(
            glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientOpenGL, 310);
        fragment.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        fragment.setAutoMapLocations(true);
        fragment.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!fragment.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(fragment.getInfoLog());

        std::vector<std::uint32_t> words;
        const auto *intermediate = fragment.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce fragment SPIR-V");
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    void check(bool condition, const char *message) {
        if (!condition) throw std::runtime_error(message);
    }

    void essl100_dialect() {
        constexpr const char *vertex_source = R"(#version 310 es
layout(location = 0) in vec2 position;
uniform float gain;
void main() { gl_Position = vec4(position * gain, 0.0, 1.0); }
)";
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0); }
)";

        const auto spirv = compile_program(vertex_source, fragment_source);
        const auto translated =
            hyprimate::shader::translate_gles2(spirv, hyprimate::shader::Gles2Stage::Vertex);
        check(static_cast<bool>(translated), translated ? "" : translated.error().c_str());
        check(translated->source.starts_with("#version 100"),
            "translator emits the ESSL 1.00 dialect");
        check(translated->source.find("#version 310") == std::string::npos,
            "translator does not retain the source dialect version");
        check(translated->reflection.attributes.size() == 1, "vertex attribute is reflected");
        check(translated->reflection.attributes.front().name == "position",
            "attribute name is reflected");
        check(translated->reflection.attributes.front().location == 0,
            "attribute bind location is reflected");
        check(translated->reflection.uniforms.size() == 1, "plain uniform is reflected");
        check(translated->reflection.uniforms.front().role ==
                  hyprimate::shader::Gles2UniformRole::Plain,
            "ordinary uniforms retain the plain role");
        check(translated->reflection.uniforms.front().source.empty(),
            "ordinary uniforms have no synthetic source mapping");
    }

    void fragment_precision_options() {
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() {
    float shade = dot(gl_FragCoord.xy, vec2(0.5));
    color = vec4(shade);
}
)";

        const auto spirv = compile_fragment(fragment_source);
        hyprimate::shader::Gles2Options options;
        const auto highp = hyprimate::shader::translate_gles2(
            spirv, hyprimate::shader::Gles2Stage::Fragment, options);
        check(static_cast<bool>(highp), highp ? "" : highp.error().c_str());
        check(highp->source.find("highp float") != std::string::npos,
            "fragment defaults to highp when required");

        options.require_fragment_highp = false;
        const auto mediump = hyprimate::shader::translate_gles2(
            spirv, hyprimate::shader::Gles2Stage::Fragment, options);
        check(static_cast<bool>(mediump), mediump ? "" : mediump.error().c_str());
        check(mediump->source.find("mediump float") != std::string::npos,
            "fragment defaults to mediump when highp is not required");
    }

    void stage_mismatch_rejected() {
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0); }
)";

        const auto spirv = compile_fragment(fragment_source);
        const auto translated =
            hyprimate::shader::translate_gles2(spirv, hyprimate::shader::Gles2Stage::Vertex);
        check(!static_cast<bool>(translated), "fragment SPIR-V is rejected for the vertex stage");
    }

    void uint32_emulation_contract() {
        constexpr const char *fragment_source = R"(#version 310 es
precision highp float;
precision highp int;
layout(location = 0) out vec4 color;
void main() {
    uint bits = uint(gl_FragCoord.x);
    color = vec4(float(bits & 1u));
}
)";

        const auto spirv = compile_fragment(fragment_source);
        hyprimate::shader::Gles2Options options;
        const auto emulated = hyprimate::shader::translate_gles2(
            spirv, hyprimate::shader::Gles2Stage::Fragment, options);
        check(static_cast<bool>(emulated), emulated ? "" : emulated.error().c_str());

        check(emulated->source.find("uint(") == std::string::npos,
            "uint32 emulation emits no native unsigned cast");

        options.emulate_uint32 = false;
        const auto native = hyprimate::shader::translate_gles2(
            spirv, hyprimate::shader::Gles2Stage::Fragment, options);
        check(!native && native.error().contains("emulation is disabled"),
            "uint32 operations are declined when emulation is disabled");
    }
}  // namespace

int main() {
    if (!glslang::InitializeProcess()) {
        std::cerr << "glslang process initialization failed\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        essl100_dialect();
        fragment_precision_options();
        stage_mismatch_rejected();
        uint32_emulation_contract();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    glslang::FinalizeProcess();
    return result;
}

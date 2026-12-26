#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

namespace hyprimate::shader::gles2_test {

    inline void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    [[nodiscard]] inline std::vector<std::uint32_t> compile_shader(
        const char *source, EShLanguage language, bool auto_map_locations = true) {
        glslang::TShader shader{language};
        shader.setStrings(&source, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 310);
        shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        if (auto_map_locations) shader.setAutoMapLocations(true);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            throw std::runtime_error(shader.getInfoLog());
        const auto *intermediate = shader.getIntermediate();
        if (!intermediate) throw std::runtime_error("glslang did not produce shader SPIR-V");
        std::vector<std::uint32_t> words;
        glslang::GlslangToSpv(*intermediate, words);
        return words;
    }

    [[nodiscard]] inline std::vector<std::uint32_t> compile_vertex(
        const char *source, bool auto_map_locations = true) {
        return compile_shader(source, EShLangVertex, auto_map_locations);
    }

    [[nodiscard]] inline std::vector<std::uint32_t> compile_fragment(
        const char *source, bool auto_map_locations = true) {
        return compile_shader(source, EShLangFragment, auto_map_locations);
    }

    struct StagePair {
        std::vector<std::uint32_t> vertex;
        std::vector<std::uint32_t> fragment;
    };

    [[nodiscard]] inline StagePair compile_pair(
        const char *vertex_source, const char *fragment_source) {
        glslang::TShader vertex{EShLangVertex};
        glslang::TShader fragment{EShLangFragment};
        const char *vertexText = vertex_source;
        const char *fragmentText = fragment_source;
        vertex.setStrings(&vertexText, 1);
        fragment.setStrings(&fragmentText, 1);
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

        StagePair pair;
        const auto *vertexIr = program.getIntermediate(EShLangVertex);
        const auto *fragmentIr = program.getIntermediate(EShLangFragment);
        if (!vertexIr || !fragmentIr) throw std::runtime_error("glslang did not produce SPIR-V");
        glslang::GlslangToSpv(*vertexIr, pair.vertex);
        glslang::GlslangToSpv(*fragmentIr, pair.fragment);
        return pair;
    }

}  // namespace hyprimate::shader::gles2_test

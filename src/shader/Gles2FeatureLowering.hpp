#pragma once

#include <expected>
#include <string>

#include <spirv_glsl.hpp>

#include "shader/Gles2Compiler.hpp"

namespace hyprimate::shader {
    [[nodiscard]] std::expected<void, std::string> configure_gles2_features(
        Gles2CompilerGLSL &compiler, Gles2Stage stage);

    [[nodiscard]] std::expected<bool, std::string> lower_gles2_feature_builtin(
        Gles2CompilerGLSL &compiler,
        spirv_cross::BuiltIn builtin,
        spirv_cross::StorageClass storage,
        std::string &emitted);

    [[nodiscard]] std::expected<bool, std::string> lower_gles2_feature_instruction(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction);

    [[nodiscard]] std::expected<bool, std::string> lower_gles2_feature_texture(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction, bool sparse);

    [[nodiscard]] std::expected<void, std::string> collect_gles2_feature_resources(
        Gles2CompilerGLSL &compiler, Gles2Reflection &reflection);
}  // namespace hyprimate::shader

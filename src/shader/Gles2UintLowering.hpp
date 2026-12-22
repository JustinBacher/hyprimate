#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include <spirv_glsl.hpp>

namespace hyprimate::shader {
    class Gles2CompilerGLSL;
    struct Gles2Reflection;

    [[nodiscard]] std::expected<void, std::string> configure_gles2_uint32(
        Gles2CompilerGLSL &compiler, bool emulate);
    [[nodiscard]] std::expected<bool, std::string> lower_gles2_uint_type(
        const Gles2CompilerGLSL &compiler,
        const spirv_cross::SPIRType &type,
        std::uint32_t id,
        std::string &emitted);
    void resolve_gles2_uint_types(std::string &source);
    [[nodiscard]] std::expected<bool, std::string> lower_gles2_uint_instruction(
        Gles2CompilerGLSL &compiler, const spirv_cross::Instruction &instruction);
    [[nodiscard]] std::expected<bool, std::string> lower_gles2_uint_bitcast(
        Gles2CompilerGLSL &compiler,
        std::uint32_t result_type,
        std::uint32_t id,
        std::uint32_t op0);
    [[nodiscard]] std::expected<void, std::string> emit_gles2_uint_prelude(
        Gles2CompilerGLSL &compiler);
    [[nodiscard]] std::expected<void, std::string> collect_gles2_uint_resources(
        const Gles2CompilerGLSL &compiler, Gles2Reflection &reflection);
}  // namespace hyprimate::shader

#include <cstring>
#include <vector>

#include "gl/Gles2PixelTransfer.hpp"
#include "gl/Gles2Resources.hpp"

namespace hyprimate::gl {
    namespace {
        [[nodiscard]] GLint query_texture_parameter(GLenum target, GLenum pname) noexcept {
            GLfloat value = 0.0F;
            glGetTexParameterfv(target, pname, &value);
            return static_cast<GLint>(value);
        }

        [[nodiscard]] std::uint32_t float_bits(float value) noexcept {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }
    }  // namespace

    GLuint gles2_generate_vertex_array(const Gles2Capabilities &caps) noexcept {
        if (!caps.vertex_array_object.available ||
            caps.vertex_array_object_entry_points.generate == nullptr) {
            return 0;
        }
        GLuint vertex_array = 0;
        caps.vertex_array_object_entry_points.generate(1, &vertex_array);
        return vertex_array;
    }

    void gles2_delete_vertex_array(const Gles2Capabilities &caps, GLuint vertex_array) noexcept {
        if (!caps.vertex_array_object.available || vertex_array == 0 ||
            caps.vertex_array_object_entry_points.remove == nullptr) {
            return;
        }
        caps.vertex_array_object_entry_points.remove(1, &vertex_array);
    }

    Gles2VertexArrayScope::Gles2VertexArrayScope(
        const Gles2Capabilities &caps, GLuint vertex_array) noexcept
        : m_bind(caps.vertex_array_object.available ? caps.vertex_array_object_entry_points.bind
                                                    : nullptr),
          m_previous(0) {
        if (m_bind == nullptr || vertex_array == 0) return;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_previous);
        m_bind(vertex_array);
    }

    Gles2VertexArrayScope::~Gles2VertexArrayScope() {
        if (m_bind != nullptr) m_bind(static_cast<GLuint>(m_previous));
    }

    std::expected<void, std::string> require_gles2_instancing(const Gles2Capabilities &caps) {
        if (caps.instanced_arrays.available) return {};
        if (caps.instanced_arrays.advertised) {
            return std::unexpected(
                "instanced draws: GL_EXT_instanced_arrays/GL_ANGLE_instanced_arrays entry "
                "points failed to resolve");
        }
        return std::unexpected(
            "instanced draws require GL_EXT_instanced_arrays or GL_ANGLE_instanced_arrays");
    }

    bool gles2_draw_arrays_instanced(const Gles2Capabilities &caps,
        GLenum primitive,
        GLint first,
        GLsizei count,
        GLsizei instances) noexcept {
        if (!caps.instanced_arrays.available) return false;
        caps.instanced_arrays_entry_points.draw_arrays(primitive, first, count, instances);
        return true;
    }

    bool gles2_draw_elements_instanced(const Gles2Capabilities &caps,
        GLenum primitive,
        GLsizei count,
        GLenum type,
        const void *indices,
        GLsizei instances) noexcept {
        if (!caps.instanced_arrays.available) return false;
        caps.instanced_arrays_entry_points.draw_elements(
            primitive, count, type, indices, instances);
        return true;
    }

    Gles2InstancedAttributeScope::Gles2InstancedAttributeScope(
        const Gles2Capabilities &caps, GLuint index, GLuint divisor) noexcept
        : m_set(caps.instanced_arrays.available
                    ? caps.instanced_arrays_entry_points.vertex_attrib_divisor
                    : nullptr),
          m_index(index) {
        if (!m_set) return;
        // EXT and ANGLE expose the same divisor query token as GLES 3.0.
        GLint previous = 0;
        glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &previous);
        m_previous = static_cast<GLuint>(previous);
        if (m_previous == divisor) {
            m_set = nullptr;
            return;
        }
        m_set(index, divisor);
    }

    Gles2InstancedAttributeScope::~Gles2InstancedAttributeScope() {
        if (m_set) m_set(m_index, m_previous);
    }

    std::expected<Gles2IndexWidth, std::string> select_gles2_index_width(
        const Gles2Capabilities &caps, std::span<const std::uint32_t> indices) {
        for (const std::uint32_t index : indices) {
            if (index < 1U << 16) continue;
            if (caps.element_index_uint.available) return Gles2IndexWidth::Uint32;
            return std::unexpected("index buffer requires GL_OES_element_index_uint: index " +
                                   std::to_string(index) + " exceeds the 16-bit range");
        }
        return Gles2IndexWidth::Uint16;
    }

    std::expected<void, std::string> require_gles2_half_float_textures(
        const Gles2Capabilities &caps, bool linear_filtering) {
        if (!caps.texture_half_float.available) {
            return std::unexpected("half-float textures require GL_OES_texture_half_float");
        }
        if (linear_filtering && !caps.texture_half_float_linear.available) {
            return std::unexpected(
                "linear half-float filtering requires GL_OES_texture_half_float_linear");
        }
        return {};
    }

    std::uint16_t gles2_float_to_half(float value) noexcept {
        const std::uint32_t bits = float_bits(value);
        const std::uint32_t sign = static_cast<std::uint32_t>((bits >> 16) & 0x8000U);
        const std::int32_t raw_exponent = static_cast<std::int32_t>((bits >> 23) & 0xFFU);
        const std::uint32_t mantissa = bits & 0x7FFFFFU;
        if (raw_exponent == 0xFF) {
            // Infinity, or a quiet/NaN payload the half keeps in its 10 bits.
            return static_cast<std::uint16_t>(sign | 0x7C00U | (mantissa != 0 ? 0x0200U : 0U));
        }
        const std::int32_t exponent = raw_exponent - 127;
        if (exponent > 15) return static_cast<std::uint16_t>(sign | 0x7C00U);
        if (exponent >= -14) {
            // Normal half: round the 13 dropped mantissa bits to nearest even.
            std::uint32_t rounded = mantissa + 0x0FFFU + ((mantissa >> 13) & 1U);
            std::int32_t half_exponent = exponent + 15;
            if (rounded & 0x800000U) {
                rounded &= 0x7FFFFFU;
                if (++half_exponent > 30) return static_cast<std::uint16_t>(sign | 0x7C00U);
            }
            return static_cast<std::uint16_t>(
                sign | (static_cast<std::uint32_t>(half_exponent) << 10) | (rounded >> 13));
        }
        if (exponent < -24) return static_cast<std::uint16_t>(sign);
        // Subnormal half: shift the implicit-bit mantissa into the 10-bit
        // field, rounding to nearest even. A carry into bit 10 lands on the
        // smallest normal, which is the correct round-up target.
        const std::uint32_t shift = static_cast<std::uint32_t>(-1 - exponent);
        const std::uint32_t mantissa_with_implicit = mantissa | 0x800000U;
        std::uint32_t quotient = mantissa_with_implicit >> shift;
        const std::uint32_t remainder = mantissa_with_implicit & ((1U << shift) - 1U);
        const std::uint32_t midpoint = 1U << (shift - 1);
        if (remainder > midpoint || (remainder == midpoint && (quotient & 1U))) ++quotient;
        return static_cast<std::uint16_t>(sign | quotient);
    }

    float gles2_half_to_float(std::uint16_t value) noexcept {
        const std::uint32_t sign = static_cast<std::uint32_t>(value & 0x8000U) << 16;
        const std::uint32_t exponent = (value >> 10) & 0x1FU;
        const std::uint32_t mantissa = value & 0x3FFU;
        std::uint32_t bits = sign;
        if (exponent == 0x1FU) {
            bits = sign | 0x7F800000U | (mantissa << 13);
        } else if (exponent != 0) {
            bits = sign | ((exponent + 112U) << 23) | (mantissa << 13);
        } else if (mantissa != 0) {
            // Subnormal: normalize into the float implicit-bit form. The
            // exponent is -14 minus the number of left shifts applied.
            std::uint32_t normalized = mantissa;
            std::uint32_t shifts = 0;
            while ((normalized & 0x400U) == 0) {
                normalized <<= 1;
                ++shifts;
            }
            normalized &= 0x3FFU;
            bits = sign | ((113U - shifts) << 23) | (normalized << 13);
        }
        float result = 0.0F;
        std::memcpy(&result, &bits, sizeof(result));
        return result;
    }

    bool gles2_upload_half_float_texture(const Gles2Capabilities &caps,
        bool linear_filtering,
        GLenum target,
        GLsizei width,
        GLsizei height,
        std::span<const float> rgba,
        std::string &error) {
        error.clear();
        if (const auto admission = require_gles2_half_float_textures(caps, linear_filtering);
            !admission) {
            error = admission.error();
            return false;
        }
        if (width <= 0 || height <= 0 ||
            rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
            error = "half-float upload size does not match the texel span";
            return false;
        }
        std::vector<std::uint16_t> texels(rgba.size());
        for (std::size_t i = 0; i < texels.size(); ++i) {
            texels[i] = gles2_float_to_half(rgba[i]);
        }
        const Gles2ClientPixelTransfer unpack(
            current_pixel_transfer_caps(), Gles2ClientPixelTransfer::Direction::Unpack);
        glTexImage2D(target, 0, GL_RGBA, width, height, 0, GL_RGBA, HALF_FLOAT_OES, texels.data());
        const GLint filter = linear_filtering ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        const GLenum status = glGetError();
        if (status != GL_NO_ERROR) {
            error = "half-float upload raised GL error " + std::to_string(status);
            return false;
        }
        return true;
    }

    Gles2TextureSamplingScope::Gles2TextureSamplingScope(
        GLenum target, const Gles2SamplerState &state) noexcept
        : m_target(target),
          m_previous{query_texture_parameter(target, GL_TEXTURE_MIN_FILTER),
              query_texture_parameter(target, GL_TEXTURE_MAG_FILTER),
              static_cast<GLenum>(query_texture_parameter(target, GL_TEXTURE_WRAP_S)),
              static_cast<GLenum>(query_texture_parameter(target, GL_TEXTURE_WRAP_T))} {
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, state.min_filter);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, state.mag_filter);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, static_cast<GLint>(state.wrap_s));
        glTexParameteri(target, GL_TEXTURE_WRAP_T, static_cast<GLint>(state.wrap_t));
    }

    Gles2TextureSamplingScope::~Gles2TextureSamplingScope() {
        glTexParameteri(m_target, GL_TEXTURE_MIN_FILTER, m_previous.min_filter);
        glTexParameteri(m_target, GL_TEXTURE_MAG_FILTER, m_previous.mag_filter);
        glTexParameteri(m_target, GL_TEXTURE_WRAP_S, static_cast<GLint>(m_previous.wrap_s));
        glTexParameteri(m_target, GL_TEXTURE_WRAP_T, static_cast<GLint>(m_previous.wrap_t));
    }

    std::expected<void, std::string> require_gles2_framebuffer_blit() {
        return std::unexpected(
            "framebuffer blit requires the ES 3.0 glBlitFramebuffer entry point; no Phase B "
            "package pass copies between framebuffers and a draw-based fallback would need a "
            "program the runtime layer owns");
    }
}  // namespace hyprimate::gl
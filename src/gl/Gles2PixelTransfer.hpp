#pragma once

#include <array>
#include <span>
#include <string_view>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    struct Gles2PixelTransferCaps {
        bool pixel_buffers = false;
        bool pack_subimage = false;
        bool unpack_subimage = false;
        bool reverse_pack_rows = false;

        explicit Gles2PixelTransferCaps(std::span<const std::string_view> extensions = {}) {
            for (const auto extension : extensions) add_extension(extension);
        }

        void add_extension(std::string_view extension) noexcept {
            pixel_buffers |= extension == "GL_NV_pixel_buffer_object";
            pack_subimage |= extension == "GL_NV_pack_subimage";
            unpack_subimage |= extension == "GL_EXT_unpack_subimage";
            reverse_pack_rows |= extension == "GL_ANGLE_pack_reverse_row_order";
        }
    };

    // Also used by the ES3 reference of the atlas uploader. In ES3 the
    // row controls and buffer bindings are core; reverse rows is optional.
    [[nodiscard]] inline Gles2PixelTransferCaps current_pixel_transfer_caps() {
        Gles2PixelTransferCaps caps;
        if (const auto *raw_version = glGetString(GL_VERSION)) {
            const std::string_view version{reinterpret_cast<const char *>(raw_version)};
            if (version.starts_with("OpenGL ES 3."))
                caps.pixel_buffers = caps.pack_subimage = caps.unpack_subimage = true;
        }
        if (const auto *raw = glGetString(GL_EXTENSIONS)) {
            std::string_view extensions{reinterpret_cast<const char *>(raw)};
            while (!extensions.empty()) {
                const auto end = extensions.find(' ');
                caps.add_extension(extensions.substr(0, end));
                if (end == std::string_view::npos) break;
                extensions.remove_prefix(end + 1);
            }
        }
        return caps;
    }

    // Preserve optional pack/unpack features without querying ES3-only state
    // on a core ES2 context. A client buffer needs tightly packed rows.
    class Gles2ClientPixelTransfer {
      public:
        enum class Direction { Pack, Unpack };
        Gles2ClientPixelTransfer(
            Gles2PixelTransferCaps caps, Direction direction, GLint alignment = 4) {
            const bool pack = direction == Direction::Pack;
            if (caps.pixel_buffers) {
                buffer_target = pack ? GL_PIXEL_PACK_BUFFER : GL_PIXEL_UNPACK_BUFFER;
                glGetIntegerv(pack ? GL_PIXEL_PACK_BUFFER_BINDING : GL_PIXEL_UNPACK_BUFFER_BINDING,
                    &m_buffer_value2);
                if (m_buffer_value2) glBindBuffer(buffer_target, 0);
            }
            reset(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, alignment);
            if (pack ? caps.pack_subimage : caps.unpack_subimage) {
                reset(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, 0);
                reset(pack ? GL_PACK_SKIP_ROWS : GL_UNPACK_SKIP_ROWS, 0);
                reset(pack ? GL_PACK_SKIP_PIXELS : GL_UNPACK_SKIP_PIXELS, 0);
            }
            if (pack && caps.reverse_pack_rows) reset(0x93A4, GL_FALSE);
        }
        ~Gles2ClientPixelTransfer() {
            for (std::size_t i = 0; i < m_count_value2; ++i)
                glPixelStorei(m_saved_value2[i].token, m_saved_value2[i].value);
            if (m_buffer_value2) glBindBuffer(buffer_target, static_cast<GLuint>(m_buffer_value2));
        }
        Gles2ClientPixelTransfer(const Gles2ClientPixelTransfer &) = delete;
        Gles2ClientPixelTransfer &operator=(const Gles2ClientPixelTransfer &) = delete;

      private:
        void reset(GLenum token, GLint target) {
            GLint value = 0;
            glGetIntegerv(token, &value);
            if (value == target) return;
            m_saved_value2[m_count_value2++] = {token, value};
            glPixelStorei(token, target);
        }
        struct PixelStore {
            GLenum token;
            GLint value;
        };
        std::array<PixelStore, 5> m_saved_value2{};
        std::size_t m_count_value2 = 0;
        GLenum buffer_target = 0;
        GLint m_buffer_value2 = 0;
    };
}  // namespace hyprimate::gl

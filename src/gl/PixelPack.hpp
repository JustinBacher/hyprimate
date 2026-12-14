#pragma once

#include <array>
#include <cstddef>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    // Readback delivers tightly packed, top-to-bottom rows, not offsets into
    // the compositor's pixel-pack buffer. Preserve its state even on a failed
    // readback. When reverse_rows is true the host exposes
    // GL_ANGLE_pack_reverse_row_order — an extension token outside the GLES 3.0
    // header — so save it and force scan order for the scope.
    class ClientPixelPack {
      public:
        explicit ClientPixelPack(bool reverse_rows = false) : m_reverse_rows(reverse_rows) {
            if (m_reverse_rows) {
                glGetIntegerv(REVERSE_ROWS, &m_saved_reverse);
                glPixelStorei(REVERSE_ROWS, GL_FALSE);
            }
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &m_buffer);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            for (std::size_t i = 0; i < FIELDS.size(); ++i) {
                glGetIntegerv(FIELDS[i], &m_saved[i]);
                glPixelStorei(FIELDS[i], FIELDS[i] == GL_PACK_ALIGNMENT ? 1 : 0);
            }
        }
        ~ClientPixelPack() {
            for (std::size_t i = 0; i < FIELDS.size(); ++i) {
                glPixelStorei(FIELDS[i], m_saved[i]);
            }
            if (m_reverse_rows) glPixelStorei(REVERSE_ROWS, m_saved_reverse);
            // The saved buffer may be deleted while the scope is alive; never
            // rebind a stale name, fall back to 0.
            const auto SAVED = static_cast<GLuint>(m_buffer);
            glBindBuffer(
                GL_PIXEL_PACK_BUFFER, SAVED != 0 && glIsBuffer(SAVED) == GL_TRUE ? SAVED : 0);
        }
        ClientPixelPack(const ClientPixelPack &) = delete;
        ClientPixelPack &operator=(const ClientPixelPack &) = delete;
        ClientPixelPack(ClientPixelPack &&) = delete;
        ClientPixelPack &operator=(ClientPixelPack &&) = delete;

      private:
        static constexpr std::array<GLenum, 4> FIELDS{
            GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS};
        static constexpr GLenum REVERSE_ROWS = 0x93A4;  // ANGLE_pack_reverse_row_order
        std::array<GLint, FIELDS.size()> m_saved{};
        GLint m_buffer = 0;
        GLint m_saved_reverse = 0;
        bool m_reverse_rows = false;
    };
}  // namespace hyprimate::gl
#pragma once

#include <array>
#include <cstddef>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    namespace detail {
        template <std::size_t N>
        class ClientPixelTransferState {
          public:
            ClientPixelTransferState(GLenum target,
                GLenum binding,
                const std::array<GLenum, N> &fields,
                bool unpack,
                bool volume = false,
                bool reverse_rows = false)
                : m_target(target),
                  m_fields(fields),
                  m_unpack(unpack),
                  m_volume(volume),
                  m_reverse_rows(reverse_rows) {
                if (m_reverse_rows) {
                    glGetIntegerv(REVERSE_ROWS, &m_saved_reverse);
                    glPixelStorei(REVERSE_ROWS, GL_FALSE);
                }
                glGetIntegerv(binding, &m_buffer);
                glBindBuffer(m_target, 0);
                for (std::size_t i = 0; i < N; ++i) {
                    if (m_unpack && !m_volume &&
                        (m_fields[i] == GL_UNPACK_IMAGE_HEIGHT ||
                            m_fields[i] == GL_UNPACK_SKIP_IMAGES))
                        continue;
                    glGetIntegerv(m_fields[i], &m_saved[i]);
                    glPixelStorei(m_fields[i],
                        (m_unpack ? GL_UNPACK_ALIGNMENT : GL_PACK_ALIGNMENT) == m_fields[i] ? 1
                                                                                            : 0);
                }
            }
            ~ClientPixelTransferState() {
                for (std::size_t i = 0; i < N; ++i) {
                    if (m_unpack && !m_volume &&
                        (m_fields[i] == GL_UNPACK_IMAGE_HEIGHT ||
                            m_fields[i] == GL_UNPACK_SKIP_IMAGES))
                        continue;
                    glPixelStorei(m_fields[i], m_saved[i]);
                }
                if (m_reverse_rows) glPixelStorei(REVERSE_ROWS, m_saved_reverse);
                const auto saved = static_cast<GLuint>(m_buffer);
                glBindBuffer(m_target, saved != 0 && glIsBuffer(saved) == GL_TRUE ? saved : 0);
            }
            ClientPixelTransferState(const ClientPixelTransferState &) = delete;
            ClientPixelTransferState &operator=(const ClientPixelTransferState &) = delete;

          private:
            static constexpr GLenum REVERSE_ROWS = 0x93A4;
            GLenum m_target;
            const std::array<GLenum, N> &m_fields;
            bool m_unpack, m_volume, m_reverse_rows;
            std::array<GLint, N> m_saved{};
            GLint m_buffer = 0, m_saved_reverse = 0;
        };
    }  // namespace detail

    class ClientPixelUnpackBuffer {
      public:
        ClientPixelUnpackBuffer() {
            glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &m_buffer);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        ~ClientPixelUnpackBuffer() {
            const auto saved = static_cast<GLuint>(m_buffer);
            glBindBuffer(
                GL_PIXEL_UNPACK_BUFFER, saved != 0 && glIsBuffer(saved) == GL_TRUE ? saved : 0);
        }
        ClientPixelUnpackBuffer(const ClientPixelUnpackBuffer &) = delete;
        ClientPixelUnpackBuffer &operator=(const ClientPixelUnpackBuffer &) = delete;

      private:
        GLint m_buffer = 0;
    };
    class ClientPixelUnpackState {
      public:
        explicit ClientPixelUnpackState(bool volume = false)
            : m_state(
                  GL_PIXEL_UNPACK_BUFFER, GL_PIXEL_UNPACK_BUFFER_BINDING, FIELDS, true, volume) {
        }

      private:
        static constexpr std::array<GLenum, 6> FIELDS{GL_UNPACK_ALIGNMENT,
            GL_UNPACK_ROW_LENGTH,
            GL_UNPACK_IMAGE_HEIGHT,
            GL_UNPACK_SKIP_PIXELS,
            GL_UNPACK_SKIP_ROWS,
            GL_UNPACK_SKIP_IMAGES};
        detail::ClientPixelTransferState<FIELDS.size()> m_state;
    };
    class ClientPixelPackState {
      public:
        explicit ClientPixelPackState(bool reverse_rows = false)
            : m_state(GL_PIXEL_PACK_BUFFER,
                  GL_PIXEL_PACK_BUFFER_BINDING,
                  FIELDS,
                  false,
                  false,
                  reverse_rows) {
        }

      private:
        static constexpr std::array<GLenum, 4> FIELDS{
            GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS};
        detail::ClientPixelTransferState<FIELDS.size()> m_state;
    };
}  // namespace hyprimate::gl

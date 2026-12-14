#pragma once

#include "PixelTransferState.hpp"

namespace hyprimate::gl {
    // Readback delivers tightly packed, top-to-bottom rows, not offsets into
    // the compositor's pixel-pack buffer. Preserve its state even on a failed
    // readback. When reverse_rows is true the host exposes
    // GL_ANGLE_pack_reverse_row_order — an extension token outside the GLES 3.0
    // header — so save it and force scan order for the scope.
    class ClientPixelPack {
      public:
        explicit ClientPixelPack(bool reverse_rows = false) : m_state(reverse_rows) {
        }
        ~ClientPixelPack() = default;
        ClientPixelPack(const ClientPixelPack &) = delete;
        ClientPixelPack &operator=(const ClientPixelPack &) = delete;
        ClientPixelPack(ClientPixelPack &&) = delete;
        ClientPixelPack &operator=(ClientPixelPack &&) = delete;

      private:
        const ClientPixelPackState m_state;
    };
}  // namespace hyprimate::gl
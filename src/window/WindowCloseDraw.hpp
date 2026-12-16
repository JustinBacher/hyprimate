#pragma once

#include "WindowAnimationCore.hpp"

namespace hyprimate::animation {
    // One draw attempt. Holds the admitted close receipt by value, never a live Record
    // pointer across callbacks. The compositor still owns the canvas and submits the draw.
    class WindowCloseDraw {
      public:
        enum class Result { Allow, Refuse, InterruptPublic, EndInterrupted };
        struct Facts {
            Box source;
            MonitorId monitor;
            FrameId frame;
            std::uint64_t bridge_serial;
            bool real_pass;
            bool includes_desktop_pixels;
        };
        struct CanvasQueries {
            std::function_ref<PassKind()> pass;
            std::function_ref<bool()> captures;
            std::function_ref<bool()> blur_mask;
        };
        struct ReceiptHooks {
            std::function_ref<bool(std::uint64_t, const CloseBridgeReceipt &)> validate_bridge;
            std::function_ref<bool(WindowAnimationCore::Record &)> revoked;
        };

        WindowCloseDraw(
            WindowAnimationCore &core, Handle handle, const CallbackLifetime::Ticket &ticket)
            : m_core(core), m_handle(handle), m_ticket(ticket) {
        }

        Result admit(const Facts &facts, const CanvasQueries &canvas, const ReceiptHooks &hooks);
        Result settle(bool drawn, const ReceiptHooks &hooks) const;
        bool real_pass() const {
            return m_real_pass;
        }
        bool has_bridge() const {
            return m_bridge.has_value();
        }

      private:
        WindowAnimationCore::Record *borrow() const;
        WindowAnimationCore::Record *borrow_bridge() const;
        Result verify_bridge(const ReceiptHooks &hooks) const;

        WindowAnimationCore &m_core;
        Handle m_handle;
        CallbackLifetime::Ticket m_ticket;
        std::size_t m_phase = std::variant_npos;
        std::optional<CloseBridgeReceipt> m_bridge;
        std::uint64_t m_fadeout = 0;
        bool m_public_owned = false;
        bool m_real_pass = false;
    };
}  // namespace hyprimate::animation

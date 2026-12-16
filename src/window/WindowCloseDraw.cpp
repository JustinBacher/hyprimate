#include "WindowAnimationGeometry.hpp"
#include "WindowCloseDraw.hpp"

namespace hyprimate::animation {
    WindowAnimationCore::Record *WindowCloseDraw::borrow() const {
        if (!m_ticket.valid()) return nullptr;
        auto *entry = m_core.record(m_handle);
        return entry && entry->phase.index() == m_phase ? entry : nullptr;
    }

    WindowAnimationCore::Record *WindowCloseDraw::borrow_bridge() const {
        auto *entry = borrow();
        if (!entry || entry->fadeout() != m_fadeout) return nullptr;
        const auto latest = WindowAnimationCore::dying_view(*entry).bridge;
        return latest && latest->serial == m_bridge->serial && latest->frame == m_bridge->frame
                   ? entry
                   : nullptr;
    }

    WindowCloseDraw::Result WindowCloseDraw::verify_bridge(const ReceiptHooks &hooks) const {
        if (!borrow_bridge()) return Result::Refuse;
        const bool valid = hooks.validate_bridge(m_fadeout, *m_bridge);
        if (!borrow_bridge()) return Result::Refuse;
        return valid ? Result::Allow : Result::InterruptPublic;
    }

    WindowCloseDraw::Result WindowCloseDraw::admit(
        const Facts &facts, const CanvasQueries &canvas, const ReceiptHooks &hooks) {
        if (!m_ticket.valid()) return Result::Refuse;
        auto *entry = m_core.record(m_handle);
        if (!entry || (entry->is_pending() && entry->pending().close.public_close_only))
            return Result::Refuse;
        m_phase = entry->phase.index();
        m_public_owned = entry->is_owned() && entry->closing().public_close_only;
        if (m_public_owned && entry->current.owner_pending) {
            // Stale queued passes (including capture passes) cannot revoke the live owner.
            m_bridge = WindowAnimationCore::dying_view(*entry).bridge;
            m_fadeout = entry->fadeout();
            if (!m_bridge || !facts.bridge_serial || facts.bridge_serial != m_bridge->serial ||
                facts.frame != m_bridge->frame || !facts.real_pass)
                return Result::Refuse;
            if (canvas.pass() != PassKind::Live || !borrow_bridge() || canvas.captures())
                return Result::Refuse;
            entry = borrow_bridge();
            if (!entry || facts.includes_desktop_pixels || !facts.monitor ||
                facts.monitor != entry->monitor || canvas.blur_mask() || !borrow_bridge())
                return Result::Refuse;
            if (!detail::same_box(facts.source, m_bridge->presentation))
                return Result::InterruptPublic;
            const auto receipt = verify_bridge(hooks);
            if (receipt != Result::Allow) return receipt;
        } else if (facts.bridge_serial) {
            return Result::Refuse;
        }
        m_real_pass = facts.real_pass && canvas.pass() == PassKind::Live;
        entry = borrow();
        if (!entry) return Result::Refuse;
        if (m_public_owned) {
            if (m_real_pass) m_real_pass = !canvas.captures();
            entry = borrow();
            if (!entry || (m_bridge && !borrow_bridge())) return Result::Refuse;
            const bool revoked = hooks.revoked(*entry);
            if (!borrow() || (m_bridge && !borrow_bridge())) return Result::Refuse;
            if (revoked) return m_real_pass ? Result::InterruptPublic : Result::Refuse;
        }
        return Result::Allow;
    }

    WindowCloseDraw::Result WindowCloseDraw::settle(bool drawn, const ReceiptHooks &hooks) const {
        auto *entry = borrow();
        if (!entry) return Result::Refuse;
        if (m_bridge) {
            const auto receipt = verify_bridge(hooks);
            if (receipt != Result::Allow) return receipt;
            entry = borrow();
        }
        if (m_public_owned) {
            const bool revoked = hooks.revoked(*entry);
            if (!borrow() || (m_bridge && !borrow_bridge())) return Result::Refuse;
            if (m_real_pass && (!drawn || revoked)) return Result::InterruptPublic;
            return drawn && !revoked ? Result::Allow : Result::Refuse;
        }
        if (!drawn && m_real_pass && entry->is_owned()) return Result::EndInterrupted;
        return drawn ? Result::Allow : Result::Refuse;
    }
}  // namespace hyprimate::animation

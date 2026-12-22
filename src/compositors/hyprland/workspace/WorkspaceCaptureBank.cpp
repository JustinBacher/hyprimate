#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprutils/math/Vector2D.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "compositors/hyprland/workspace/WorkspaceCaptureBank.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"

namespace hyprimate::workspace {

    BudgetedFramebuffer::BudgetedFramebuffer(SP<Render::IFramebuffer> framebuffer)
        : m_framebuffer(std::move(framebuffer)) {
    }

    [[nodiscard]] BudgetedFramebuffer::operator bool() const noexcept {
        return m_framebuffer != nullptr;
    }

    [[nodiscard]] const SP<Render::IFramebuffer> &BudgetedFramebuffer::framebuffer()
        const noexcept {
        return m_framebuffer;
    }

    [[nodiscard]] BudgetedFramebuffer::operator const SP<Render::IFramebuffer> &() const noexcept {
        return m_framebuffer;
    }

    [[nodiscard]] Render::IFramebuffer *BudgetedFramebuffer::get() const noexcept {
        return m_framebuffer.get();
    }

    [[nodiscard]] Render::IFramebuffer *BudgetedFramebuffer::operator->() const noexcept {
        return m_framebuffer.get();
    }

    [[nodiscard]] Render::IFramebuffer &BudgetedFramebuffer::operator*() const {
        return *m_framebuffer;
    }

    [[nodiscard]] WP<Render::IFramebuffer> BudgetedFramebuffer::weak() const noexcept {
        return WP<Render::IFramebuffer>{m_framebuffer};
    }

    void BudgetedFramebuffer::reset() noexcept {
        m_framebuffer.reset();
    }

    void BudgetedFramebuffer::swap(BudgetedFramebuffer &other) noexcept {
        std::swap(m_framebuffer, other.m_framebuffer);
    }

    std::uint64_t WorkspaceCaptureBank::framebuffer_bytes(
        const SP<Render::IFramebuffer> &framebuffer) noexcept {
        return framebuffer
                   ? static_cast<std::uint64_t>(framebuffer->m_size.x) *
                         static_cast<std::uint64_t>(framebuffer->m_size.y) *
                         hyprimate::shader::hyprland::drm_bytes_per_pixel(framebuffer->m_drmFormat)
                   : 0;
    }

    void WorkspaceCaptureBank::prune() {
        std::erase_if(m_ledger, [](const Charge &charge) { return charge.framebuffer.expired(); });
    }

    std::uint64_t WorkspaceCaptureBank::monitor_bytes(MonitorKey key) {
        prune();
        std::uint64_t total = 0;
        for (const auto &charge : m_ledger) {
            if (charge.monitor_key == key) {
                total = saturating_add(total, charge.bytes);
            }
        }
        return total;
    }

    std::uint64_t WorkspaceCaptureBank::total_bytes() {
        prune();
        std::uint64_t total = 0;
        for (const auto &charge : m_ledger) {
            total = saturating_add(total, charge.bytes);
        }
        return total;
    }

    bool WorkspaceCaptureBank::is_charged(const SP<Render::IFramebuffer> &framebuffer) {
        if (!framebuffer) {
            return false;
        }
        prune();
        return std::ranges::any_of(
            m_ledger, [&](const Charge &charge) { return charge.framebuffer == framebuffer; });
    }

    CaptureAllocation WorkspaceCaptureBank::allocate(MonitorKey key,
        const Vector2D &size,
        std::uint32_t format,
        const NColorManagement::PImageDescription &description,
        std::string_view label) {
        CaptureAllocation result;
        const bool wide_color =
            hyprimate::shader::hyprland::drm_bytes_per_pixel(static_cast<DRMFormat>(format)) == 8;
        const auto bytesValue = capture_extent_bytes(size.x, size.y, wide_color);
        if (!bytesValue) {
            result.outcome = CaptureAllocationOutcome::InvalidExtent;
            return result;
        }
        result.bytes = *bytesValue;
        if (!g_pHyprRenderer) {
            result.outcome = CaptureAllocationOutcome::NotReady;
            return result;
        }
        const gl::ScopedCompositorContext context{};
        if (!context) {
            result.outcome = CaptureAllocationOutcome::NotReady;
            return result;
        }
        prune();
        std::uint64_t monitor_total = 0;
        std::uint64_t grand_total = 0;
        for (const auto &charge : m_ledger) {
            grand_total = saturating_add(grand_total, charge.bytes);
            if (charge.monitor_key == key) {
                monitor_total = saturating_add(monitor_total, charge.bytes);
            }
        }
        result.monitor_bytes = monitor_total;
        result.total_bytes = grand_total;
        if (!capture_allocation_allowed({.bytes = *bytesValue,
                .monitor_bytes = monitor_total,
                .total_bytes = grand_total,
                .wide_color = wide_color})) {
            result.outcome = CaptureAllocationOutcome::BudgetExceeded;
            return result;
        }
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const gl::FramebufferAllocationState state;
        auto framebuffer = gl::retain_native(g_pHyprRenderer->createFB(std::string{label}));
        if (!framebuffer || !framebuffer->alloc(static_cast<int>(size.x),
                                static_cast<int>(size.y),
                                static_cast<DRMFormat>(format))) {
            result.outcome = CaptureAllocationOutcome::AllocationFailed;
            return result;
        }
        framebuffer->setImageDescription(description);
        m_ledger.push_back(Charge{.framebuffer = WP<Render::IFramebuffer>{framebuffer},
            .monitor_key = key,
            .bytes = *bytesValue});
        result.framebuffer = BudgetedFramebuffer{std::move(framebuffer)};
        result.outcome = CaptureAllocationOutcome::Allocated;
        return result;
    }

    BudgetedFramebuffer WorkspaceCaptureBank::make_unbudgeted(std::string_view label) {
        if (!g_pHyprRenderer) {
            return {};
        }
        return BudgetedFramebuffer{
            gl::retain_native(g_pHyprRenderer->createFB(std::string{label}))};
    }

    std::uint64_t WorkspaceCaptureBank::saturating_add(
        std::uint64_t lhs, std::uint64_t rhs) noexcept {
        return rhs > std::numeric_limits<std::uint64_t>::max() - lhs
                   ? std::numeric_limits<std::uint64_t>::max()
                   : lhs + rhs;
    }

}  // namespace hyprimate::workspace
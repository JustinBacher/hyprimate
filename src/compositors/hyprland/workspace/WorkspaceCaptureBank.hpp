#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <drm_fourcc.h>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprutils/math/Vector2D.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "gl/FramebufferAllocationState.hpp"
#include "workspace/WorkspaceCapturePlan.hpp"

namespace hyprimate::workspace {

    // One borrowed plugin framebuffer, and nothing else: storage ownership
    // stays with the slot that holds this handle (or, during the transition
    // in WorkspaceCaptureBuffers.cpp, with the legacy
    // SP<Render::IFramebuffer> slot the handle's framebuffer() was copied
    // into). The bank keeps one weak record per allocation, so the charge
    // lives for the full borrow lifetime: it is counted once however many
    // slots alias the image, and it drops only when the last strong borrow
    // dies — including the native retirement anchor, swept by
    // collect_native_resources(). There is no manual subtract at release
    // sites to drift against the allocation sites.
    class BudgetedFramebuffer {
      public:
        BudgetedFramebuffer() = default;
        explicit BudgetedFramebuffer(SP<Render::IFramebuffer> framebuffer)
            : m_framebuffer(std::move(framebuffer)) {
        }

        [[nodiscard]] explicit operator bool() const noexcept {
            return m_framebuffer != nullptr;
        }
        [[nodiscard]] const SP<Render::IFramebuffer> &framebuffer() const noexcept {
            return m_framebuffer;
        }
        [[nodiscard]] operator const SP<Render::IFramebuffer> &() const noexcept {
            return m_framebuffer;
        }
        [[nodiscard]] Render::IFramebuffer *get() const noexcept {
            return m_framebuffer.get();
        }
        [[nodiscard]] Render::IFramebuffer *operator->() const noexcept {
            return m_framebuffer.get();
        }
        [[nodiscard]] Render::IFramebuffer &operator*() const {
            return *m_framebuffer;
        }
        [[nodiscard]] WP<Render::IFramebuffer> weak() const noexcept {
            return WP<Render::IFramebuffer>{m_framebuffer};
        }
        void reset() noexcept {
            m_framebuffer.reset();
        }
        void swap(BudgetedFramebuffer &other) noexcept {
            std::swap(m_framebuffer, other.m_framebuffer);
        }

      private:
        SP<Render::IFramebuffer> m_framebuffer;
    };

    enum class CaptureAllocationOutcome {
        Allocated,
        InvalidExtent,
        BudgetExceeded,
        AllocationFailed,
        NotReady,
    };

    struct CaptureAllocation {
        BudgetedFramebuffer framebuffer;
        CaptureAllocationOutcome outcome = CaptureAllocationOutcome::AllocationFailed;
        std::uint64_t bytes = 0;
        // Totals as seen by the budget decision, before this allocation.
        std::uint64_t monitor_bytes = 0;
        std::uint64_t total_bytes = 0;

        [[nodiscard]] explicit operator bool() const noexcept {
            return outcome == CaptureAllocationOutcome::Allocated && framebuffer;
        }
    };

    // Framebuffer allocation and charge/liveness policy for workspace
    // captures, extracted from CWorkspaceAnimation::Impl.
    //
    // Budgets are unchanged: capture_allocation_allowed() enforces the
    // per-monitor and global limits from WorkspaceCapturePlan against the
    // live-record totals below. A record is appended only after the native
    // allocation succeeds, so a failed or refused allocation never counts,
    // and a partially assembled bank is released by ordinary destruction of
    // its not-yet-committed handles, never by manual per-slot subtraction.
    //
    // GL ownership is unchanged: allocation runs inside a
    // ScopedCompositorContext, under the framebuffer binding guard and
    // FramebufferAllocationState, and the result is retain_native()d in its
    // creating context. Monitor readiness (an Impl concern) is the caller's
    // precondition; extent, renderer/context presence, budget and native
    // allocation failure are reported through CaptureAllocationOutcome.
    //
    // Not thread-safe, like the Hyprland SP/WP it observes: the compositor
    // thread is the only caller.
    class WorkspaceCaptureBank {
      public:
        // Opaque per-monitor account key (Impl::monitor_key today).
        using MonitorKey = std::uintptr_t;

        WorkspaceCaptureBank() = default;
        WorkspaceCaptureBank(const WorkspaceCaptureBank &) = delete;
        WorkspaceCaptureBank &operator=(const WorkspaceCaptureBank &) = delete;
        WorkspaceCaptureBank(WorkspaceCaptureBank &&) = delete;
        WorkspaceCaptureBank &operator=(WorkspaceCaptureBank &&) = delete;

        // Level-zero color bytes at the rate capture_extent_bytes() charges;
        // mipmaps, padding, depth/stencil and renderer-private data excluded.
        [[nodiscard]] static std::uint64_t framebuffer_bytes(
            const SP<Render::IFramebuffer> &framebuffer) noexcept {
            return framebuffer ? static_cast<std::uint64_t>(framebuffer->m_size.x) *
                                     static_cast<std::uint64_t>(framebuffer->m_size.y) *
                                     hyprimate::shader::hyprland::drm_bytes_per_pixel(
                                         framebuffer->m_drmFormat)
                               : 0;
        }

        // Drop every record whose framebuffer has died. Runs on each query,
        // so totals are always live-record totals, never a maintained sum.
        void prune() {
            std::erase_if(
                m_ledger, [](const Charge &charge) { return charge.framebuffer.expired(); });
        }

        [[nodiscard]] std::uint64_t monitor_bytes(MonitorKey key) {
            prune();
            std::uint64_t total = 0;
            for (const auto &charge : m_ledger) {
                if (charge.monitor_key == key) {
                    total = saturating_add(total, charge.bytes);
                }
            }
            return total;
        }

        [[nodiscard]] std::uint64_t total_bytes() {
            prune();
            std::uint64_t total = 0;
            for (const auto &charge : m_ledger) {
                total = saturating_add(total, charge.bytes);
            }
            return total;
        }

        [[nodiscard]] bool is_charged(const SP<Render::IFramebuffer> &framebuffer) {
            if (!framebuffer) {
                return false;
            }
            prune();
            return std::ranges::any_of(
                m_ledger, [&](const Charge &charge) { return charge.framebuffer == framebuffer; });
        }

        // Allocate one budgeted capture framebuffer. On any non-Allocated
        // outcome no record is appended and no image escapes.
        [[nodiscard]] CaptureAllocation allocate(MonitorKey key,
            const Vector2D &size,
            std::uint32_t format,
            const NColorManagement::PImageDescription &description,
            std::string_view label = "hyprimate workspace capture") {
            CaptureAllocation result;
            const bool wide_color = hyprimate::shader::hyprland::drm_bytes_per_pixel(
                                        static_cast<DRMFormat>(format)) == 8;
            const auto BYTES = capture_extent_bytes(size.x, size.y, wide_color);
            if (!BYTES) {
                result.outcome = CaptureAllocationOutcome::InvalidExtent;
                return result;
            }
            result.bytes = *BYTES;
            if (!g_pHyprRenderer) {
                result.outcome = CaptureAllocationOutcome::NotReady;
                return result;
            }
            const gl::ScopedCompositorContext CONTEXT{};
            if (!CONTEXT) {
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
            if (!capture_allocation_allowed({.bytes = *BYTES,
                    .monitor_bytes = monitor_total,
                    .total_bytes = grand_total,
                    .wide_color = wide_color})) {
                result.outcome = CaptureAllocationOutcome::BudgetExceeded;
                return result;
            }
            const Render::GL::CFramebufferBindingGuard BINDINGS{g_pHyprRenderer->glBackend()};
            const gl::FramebufferAllocationState STATE;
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
                .bytes = *BYTES});
            result.framebuffer = BudgetedFramebuffer{std::move(framebuffer)};
            result.outcome = CaptureAllocationOutcome::Allocated;
            return result;
        }

        // The one deliberate budget bypass, preserved from Impl: in the
        // Legacy capture profile the scene-resources blur framebuffer is
        // created unallocated and handed to Render::CSceneResources, which
        // owns its allocation lifecycle. Never store the result in a
        // budgeted capture slot. The caller must already hold the
        // compositor context, exactly as the former inline createFB did.
        [[nodiscard]] BudgetedFramebuffer make_unbudgeted(std::string_view label) {
            if (!g_pHyprRenderer) {
                return {};
            }
            return BudgetedFramebuffer{
                gl::retain_native(g_pHyprRenderer->createFB(std::string{label}))};
        }

      private:
        // Weak framebuffer identity only: never keeps an image alive, only
        // observes whether the borrows (slots, queues, retirement anchors)
        // still hold it.
        struct Charge {
            WP<Render::IFramebuffer> framebuffer;
            MonitorKey monitor_key = 0;
            std::uint64_t bytes = 0;
        };

        static std::uint64_t saturating_add(std::uint64_t lhs, std::uint64_t rhs) noexcept {
            return rhs > std::numeric_limits<std::uint64_t>::max() - lhs
                       ? std::numeric_limits<std::uint64_t>::max()
                       : lhs + rhs;
        }

        std::vector<Charge> m_ledger;
    };

}  // namespace hyprimate::workspace

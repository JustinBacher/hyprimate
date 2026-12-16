#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <hyprland/src/helpers/cm/ColorManagement.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprutils/math/Vector2D.hpp>

namespace Render {
    class IFramebuffer;
}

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
        explicit BudgetedFramebuffer(SP<Render::IFramebuffer> framebuffer);

        [[nodiscard]] explicit operator bool() const noexcept;
        [[nodiscard]] const SP<Render::IFramebuffer> &framebuffer() const noexcept;
        [[nodiscard]] operator const SP<Render::IFramebuffer> &() const noexcept;
        [[nodiscard]] Render::IFramebuffer *get() const noexcept;
        [[nodiscard]] Render::IFramebuffer *operator->() const noexcept;
        [[nodiscard]] Render::IFramebuffer &operator*() const;
        [[nodiscard]] WP<Render::IFramebuffer> weak() const noexcept;
        void reset() noexcept;
        void swap(BudgetedFramebuffer &other) noexcept;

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
            const SP<Render::IFramebuffer> &framebuffer) noexcept;

        // Drop every record whose framebuffer has died. Runs on each query,
        // so totals are always live-record totals, never a maintained sum.
        void prune();

        [[nodiscard]] std::uint64_t monitor_bytes(MonitorKey key);
        [[nodiscard]] std::uint64_t total_bytes();

        [[nodiscard]] bool is_charged(const SP<Render::IFramebuffer> &framebuffer);

        // Allocate one budgeted capture framebuffer. On any non-Allocated
        // outcome no record is appended and no image escapes.
        [[nodiscard]] CaptureAllocation allocate(MonitorKey key,
            const Vector2D &size,
            std::uint32_t format,
            const NColorManagement::PImageDescription &description,
            std::string_view label = "hyprimate workspace capture");

        // The one deliberate budget bypass, preserved from Impl: in the
        // Legacy capture profile the scene-resources blur framebuffer is
        // created unallocated and handed to Render::CSceneResources, which
        // owns its allocation lifecycle. Never store the result in a
        // budgeted capture slot. The caller must already hold the
        // compositor context, exactly as the former inline createFB did.
        [[nodiscard]] BudgetedFramebuffer make_unbudgeted(std::string_view label);

      private:
        // Weak framebuffer identity only: never keeps an image alive, only
        // observes whether the borrows (slots, queues, retirement anchors)
        // still hold it.
        struct Charge {
            WP<Render::IFramebuffer> framebuffer;
            MonitorKey monitor_key = 0;
            std::uint64_t bytes = 0;
        };

        static std::uint64_t saturating_add(std::uint64_t lhs, std::uint64_t rhs) noexcept;

        std::vector<Charge> m_ledger;
    };

}  // namespace hyprimate::workspace
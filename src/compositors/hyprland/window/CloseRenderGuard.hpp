#pragma once

#include <cstdint>
#include <optional>
#include <variant>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include "HyprWindowAnimations.hpp"
#include "window/CloseBatch.hpp"
#include "window/WindowAnimationHandle.hpp"
#include "window/WindowAnimationPort.hpp"

class CHyprWindowPort;

// Shared by the submission boundary and the queued pass. Raw model/port pointers are
// consulted only while both owner tickets remain valid.
struct CloseRenderGuard {
    struct PlainRoute {};
    struct PoseRoute {
        hyprimate::animation::ClosePoseReceipt receipt;
        bool is_owner = false;
    };
    struct BridgeRoute {
        hyprimate::animation::CloseBridgeReceipt receipt;
    };
    enum class NativeFallbackKind { Workspace, Pending, Denied };
    struct NativeFallbackRoute {
        NativeFallbackKind kind = NativeFallbackKind::Denied;
    };
    using Route = std::variant<PlainRoute, PoseRoute, BridgeRoute, NativeFallbackRoute>;
    enum class Authorization { Native, PublicCloseOnly };
    enum class ScreenShare { Allowed, Private };
    enum class CenteredClose { Ordinary, Centered };
    hyprimate::animation::CallbackLifetime::Ticket renderer, model;
    HyprWindowAnimations *animations = nullptr;
    CHyprWindowPort *port = nullptr;
    SP<Desktop::IFadeout> native;
    PHLMONITOR monitor;
    PHLWORKSPACE workspace;
    Desktop::eFadeoutPlane plane = Desktop::FADEOUT_PLANE_WINDOW_TILED;
    std::uint64_t fadeout = 0;
    std::optional<hyprimate::animation::Handle> handle;
    SP<Render::IFramebuffer> snapshot{};
    hyprimate::Box snapshot_source{};
    std::uint32_t monitor_transform = 0;
    std::uint32_t snapshot_texture = 0;
    Route route = PlainRoute{};
    Authorization authorization = Authorization::Native;
    ScreenShare screen_share = ScreenShare::Allowed;
    CenteredClose centered = CenteredClose::Ordinary;
    [[nodiscard]] const PoseRoute *pose_route() const {
        return std::get_if<PoseRoute>(&route);
    }
    [[nodiscard]] PoseRoute *pose_route() {
        return std::get_if<PoseRoute>(&route);
    }
    [[nodiscard]] const BridgeRoute *bridge_route() const {
        return std::get_if<BridgeRoute>(&route);
    }
    [[nodiscard]] BridgeRoute *bridge_route() {
        return std::get_if<BridgeRoute>(&route);
    }
    [[nodiscard]] const hyprimate::animation::ClosePoseReceipt *pose_receipt() const {
        const auto *p = pose_route();
        return p ? &p->receipt : nullptr;
    }
    [[nodiscard]] const hyprimate::animation::CloseBridgeReceipt *bridge_receipt() const {
        const auto *b = bridge_route();
        return b ? &b->receipt : nullptr;
    }
    [[nodiscard]] bool is_pose_owner() const {
        const auto *p = pose_route();
        return p && p->is_owner;
    }
    [[nodiscard]] bool is_public_close_only() const {
        return authorization == Authorization::PublicCloseOnly;
    }
    [[nodiscard]] bool is_no_screen_share() const {
        return screen_share == ScreenShare::Private;
    }
    [[nodiscard]] bool is_centered_close() const {
        return centered == CenteredClose::Centered;
    }
    [[nodiscard]] std::optional<NativeFallbackKind> native_fallback_kind() const {
        if (const auto *f = std::get_if<NativeFallbackRoute>(&route)) return f->kind;
        return std::nullopt;
    }
    [[nodiscard]] bool bridge_current() const;
    [[nodiscard]] bool valid(Render::CRenderContext &ctx, bool require_native = false) const;
    void physical_failure(Render::CRenderContext &ctx) const;
    void physical_presented(Render::CRenderContext &ctx, bool submitted) const;
};

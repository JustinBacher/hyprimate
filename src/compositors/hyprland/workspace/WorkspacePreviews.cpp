#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "compositors/hyprland/workspace/WorkspacePreviewService.hpp"
#include "gl/GlScopes.hpp"

using workspace_animation_detail::capture_format;
using workspace_animation_detail::copy_opaque;
using workspace_animation_detail::numbered;

namespace {
    // The preview service borrows only the animation's format/copy and
    // scene-safety helpers; the inventory gate and turn state stay with the
    // port methods below. These helpers keep their original signatures and
    // delegate the thumbnail algorithm (allocation, downsampling copy and
    // mipmap completion, profile tracking) to the service. The scene-safety
    // borrow is a function_ref to a lambda capturing the owning Impl, so the
    // callback and the service borrowing it are built locally and run
    // synchronously within each call below; a null owner denies the capture.
    void track_preview(CWorkspaceAnimation::Impl::MonitorState &entry,
        const SP<Render::IFramebuffer> &image) noexcept {
        hyprimate::workspace::WorkspacePreviewService::track_preview(entry.profile_previews, image);
    }

    SP<Render::IFramebuffer> preview_target(
        CWorkspaceAnimation::Impl *owner, const PHLMONITOR &monitor, int longest_side) {
        if (!owner) {
            return nullptr;
        }
        const auto sceneSafe = [owner] { return owner->scene_safe(); };
        const hyprimate::workspace::WorkspacePreviewService service{
            {.capture_format = capture_format,
                .copy_opaque = copy_opaque,
                .scene_safe = sceneSafe}};
        return service.preview_target(monitor, longest_side);
    }

    template <class Allowed>
    bool write_thumbnail(CWorkspaceAnimation::Impl *owner,
        const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &thumbnail,
        const Allowed &allowed) {
        if (!owner) {
            return false;
        }
        const auto sceneSafe = [owner] { return owner->scene_safe(); };
        const hyprimate::workspace::WorkspacePreviewService service{
            {.capture_format = capture_format,
                .copy_opaque = copy_opaque,
                .scene_safe = sceneSafe}};
        return service.write_thumbnail(source, thumbnail, allowed);
    }

    bool write_thumbnail(CWorkspaceAnimation::Impl *owner,
        const SP<Render::IFramebuffer> &source,
        const SP<Render::IFramebuffer> &thumbnail) {
        if (!owner) {
            return false;
        }
        const auto sceneSafe = [owner] { return owner->scene_safe(); };
        const hyprimate::workspace::WorkspacePreviewService service{
            {.capture_format = capture_format,
                .copy_opaque = copy_opaque,
                .scene_safe = sceneSafe}};
        return service.write_thumbnail(source, thumbnail);
    }
}  // namespace

void CWorkspaceAnimation::Impl::remember_wallpaper(const PHLMONITOR &monitor,
    const PHLWORKSPACE &workspace,
    const SP<Render::IFramebuffer> &source) {
    if (!workspace || !source) {
        return;
    }
    using Observation = hyprimate::workspace::
        WallpaperObservation<PHLWORKSPACEREF, PHLMONITORREF, WallpaperSignature>;
    const Observation observation{.workspace = workspace,
        .monitor = monitor,
        .signature = {.allocation = {.size = monitor->m_transformedSize,
                          .format = source->m_drmFormat,
                          .description = source->imageDescription()},
            .transform = monitor->m_transform}};
    const auto copy = [&](SP<Render::IFramebuffer> image) {
        if (!image) {
            image = preview_target(this, monitor, 256);
        }
        return write_thumbnail(this, source, image) ? image : nullptr;
    };
    hyprimate::workspace::WorkspaceTurn::observe_wallpaper(m_observed, observation, copy);
}

std::vector<hyprimate::workspace::InventoryWorkspaceFact>
CWorkspaceAnimation::Impl::InventoryPort::workspaces() const {
    std::vector<hyprimate::workspace::InventoryWorkspaceFact> facts;
    facts.reserve(workspace_count());
    for (const auto &weak : State::Workspace::state()->workspaces()) {
        const auto workspaceValue = weak.lock();
        if (!workspaceValue) {
            continue;
        }
        const auto monitorValue = workspaceValue->m_monitor.lock();
        const bool specialValue = workspaceValue->type() == Workspace::eWorkspaceType::SPECIAL;
        hyprimate::workspace::InventoryWorkspaceFact fact{
            .workspace = owner->association_for(workspaceValue),
            .endpoint = {.identity = specialValue ? owner->m_compositions.get({}, workspaceValue)
                                                  : owner->m_compositions.get(workspaceValue, {}),
                .numbered = numbered(workspaceValue),
                .special = specialValue,
                .owner = monitorValue ? static_cast<std::uint64_t>(monitorValue->m_id) : UINT64_MAX,
                .monitor_x = monitorValue ? monitorValue->m_position.x : 0,
                .monitor_y = monitorValue ? monitorValue->m_position.y : 0,
                .monitor_width = monitorValue ? monitorValue->m_size.x : 1,
                .monitor_height = monitorValue ? monitorValue->m_size.y : 1},
            .name = workspaceValue->addressableName(),
            .wallpaper = {},
            .owner_ready = owner->ready(monitorValue),
            .local = monitorValue == monitor,
            .has_windows = workspaceValue->getWindowCount() != 0,
            .has_retiring = !Desktop::fadingOutState()->fadeouts().empty()};
        if (monitorValue) {
            const WallpaperSignature signature{
                .allocation = {.size = monitorValue->m_transformedSize,
                    .format = capture_format(monitorValue),
                    .description = monitorValue->workBufferImageDescription()},
                .transform = monitorValue->m_transform};
            fact.wallpaper = owner->image_handle(owner->m_observed.find(
                PHLWORKSPACEREF{workspaceValue}, PHLMONITORREF{monitorValue}, signature));
        }
        facts.push_back(std::move(fact));
    }
    return facts;
}

bool CWorkspaceAnimation::Impl::InventoryPort::allowed() const {
    if (revoked || !owner || Impl::HookBridge::active<Impl>() != owner || !owner->scene_safe() ||
        !owner->ready(monitor) || owner->state(monitor) != entry ||
        owner->m_inventory_revision != inventory_revision) {
        revoked = true;
        return false;
    }
    const auto *current = owner->turn(monitor);
    const bool allowedValue = current && current == turn_identity && current->drawable() &&
                              current->revision() == turn_revision &&
                              owner->composition_id(monitor) == composition_identity;
    revoked = !allowedValue;
    return allowedValue;
}

std::shared_ptr<void> CWorkspaceAnimation::Impl::InventoryPort::local_wallpaper(int side) const {
    if (!allowed()) {
        return {};
    }
    const auto captureScope = owner->m_capture_activity.preview_depth();
    const auto wallpaperValue = entry->destination_frame.wallpaper;
    const auto image = preview_target(owner, monitor, side);
    if (!write_thumbnail(owner, wallpaperValue, image, [&] { return allowed(); })) {
        return nullptr;
    }
    track_preview(*entry, image);
    return owner->image_handle(image);
}

hyprimate::workspace::PreviewCaptureFacts CWorkspaceAnimation::Impl::InventoryPort::capture_facts(
    hyprimate::workspace::WorkspaceAssociation workspace) const {
    const auto workspaceValue = owner->resolve_workspace(workspace);
    const auto monitorValue = workspaceValue ? workspaceValue->m_monitor.lock() : nullptr;
    return hyprimate::workspace::WorkspacePreviewService::capture_facts(
        owner->ready(monitorValue), monitorValue == monitor, monitorValue);
}

std::shared_ptr<void> CWorkspaceAnimation::Impl::InventoryPort::capture(
    hyprimate::workspace::WorkspaceAssociation workspace,
    const std::shared_ptr<void> &wallpaper,
    hyprimate::workspace::PreviewCapturePlan plan) const {
    const auto workspaceValue = owner->resolve_workspace(workspace);
    return workspaceValue ? owner->image_handle(owner->capture_preview(
                                *this, workspaceValue, owner->image_from_handle(wallpaper), plan))
                          : nullptr;
}

SP<Render::IFramebuffer> CWorkspaceAnimation::Impl::capture_preview(const InventoryPort &port,
    const PHLWORKSPACE &workspace,
    const SP<Render::IFramebuffer> &paper,
    hyprimate::workspace::PreviewCapturePlan plan) {
    // The gate callbacks and the entry-owned scratch/resources, capture depth
    // and profile list are borrowed for this call only; the nested scene
    // capture itself (local presentation scratch vs. fresh remote target and
    // blur resources) lives in WorkspacePreviewService::capture_preview.
    if (!port.owner || port.owner != this || Impl::HookBridge::active<Impl>() != this) {
        return {};
    }
    const auto sceneSafe = [this] { return scene_safe(); };
    const hyprimate::workspace::WorkspacePreviewService service{
        {.capture_format = capture_format, .copy_opaque = copy_opaque, .scene_safe = sceneSafe}};
    return service.capture_preview({.workspace = workspace,
        .wallpaper = paper,
        .plan = plan,
        .allowed = [&] { return port.allowed(); },
        .revoke = [&] { port.revoked = true; },
        .ready = [&](const PHLMONITOR &ready_monitor) { return ready(ready_monitor); },
        .port_monitor = port.monitor,
        .presentation = port.entry ? port.entry->presentation : SP<Render::IFramebuffer>{},
        .source_resources =
            port.entry ? port.entry->source_resources : SP<Render::CSceneResources>{},
        .scene_capturer = m_scene_capturer ? &*m_scene_capturer : nullptr,
        .original = render_original(),
        .profile_key = profile_key(),
        .capture_scope = [&] { return m_capture_activity.preview_depth(); },
        .profile_previews = port.entry ? &port.entry->profile_previews : nullptr});
}

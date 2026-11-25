#pragma once

#include <array>
#include <optional>

#include <hyprgraphics/egl/Egl.hpp>
#include <hyprland/src/render/Texture.hpp>

#include "gl/NativeResource.hpp"
#include "shader/GlesRuntime.hpp"
#include "workspace/WorkspaceFrame.hpp"

namespace hyprimate::workspace {
    // This is the accumulated scene layout, not independent layer images.
    // In individual-window captures bottom and windows intentionally alias;
    // such a capture can never provide the window-coverage shader view.
    inline bool aggregate_endpoint_layout(const WorkspaceCapture &capture) {
        return capture.layered && capture.live_mix == 1.0 &&
            (!capture.floating || capture.floating->empty()) &&
            capture.top.accumulated == capture.composite &&
            capture.windows.backdrop == capture.bottom.accumulated &&
            capture.top.backdrop == capture.windows.accumulated &&
            capture.composite != capture.windows.accumulated &&
            capture.composite != capture.bottom.accumulated &&
            capture.windows.accumulated != capture.bottom.accumulated;
    }

    using WorkspaceViewNames = std::array<GLuint, shader::WORKSPACE_VIEW_COUNT>;

    // Called only after the current output turn establishes the receipt and
    // capture owner for both endpoints. The resulting names cannot escape the
    // synchronous render; the caller pins the owning capture slots until return.
    inline std::optional<WorkspaceViewNames> lease_workspace_views(
        const WorkspaceCapture &source, const WorkspaceCapture &destination,
        const SP<Render::IFramebuffer> &presentation, Vector2D extent,
        shader::WorkspaceCaptureProfile profile) {
        using shader::WorkspaceCaptureProfile;
        using shader::WorkspaceView;
        const bool coverage = profile == WorkspaceCaptureProfile::WindowCoverage;
        if (profile == WorkspaceCaptureProfile::Legacy || !source.shader_receipt ||
            !destination.shader_receipt || source.shader_receipt == destination.shader_receipt ||
            source.identity == destination.identity || !presentation ||
            !presentation->isAllocated() || !gl::native_current(presentation) ||
            presentation->m_size != extent || presentation->getMirrorTexture()) return {};
        const auto encoding = presentation->imageDescription();
        const auto output = presentation->getTexture();
        const auto format = Hyprgraphics::Egl::getPixelFormatFromDRM(presentation->m_drmFormat);
        if (!encoding || !output || !output->m_texID || !format || !format->withAlpha) return {};
        WorkspaceViewNames names{};
        const auto add = [&](bool target, WorkspaceView view, const SP<Render::IFramebuffer> &image) {
            if (!image || image == presentation || !gl::native_current(image) ||
                !image->isAllocated() || image->m_size != extent || image->getMirrorTexture() ||
                image->m_drmFormat != presentation->m_drmFormat) return false;
            const auto description = image->imageDescription();
            const auto texture = image->getTexture();
            if (!description || description->value() != encoding->value() || !texture ||
                texture->m_size != extent || texture->m_type != Render::TEXTURE_RGBA ||
                texture->m_drmFormat != image->m_drmFormat ||
                texture->m_transform != HYPRUTILS_TRANSFORM_NORMAL || !texture->m_texID ||
                texture->m_texID == output->m_texID) return false;
            for (const auto existing : names)
                if (existing == texture->m_texID) return false;
            names[shader::workspace_view_index(target, view)] = texture->m_texID;
            return true;
        };
        const auto lease = [&](bool target, const WorkspaceCapture &capture) {
            if (coverage)
                return aggregate_endpoint_layout(capture) &&
                    add(target, WorkspaceView::BeforeWindows, capture.bottom.accumulated) &&
                    add(target, WorkspaceView::AfterWindows, capture.windows.accumulated) &&
                    add(target, WorkspaceView::AfterShell, capture.composite);
            return !capture.layered && add(target, WorkspaceView::Composite, capture.composite);
        };
        if (!lease(false, source) || !lease(true, destination)) return {};
        return names;
    }
}  // namespace hyprimate::workspace

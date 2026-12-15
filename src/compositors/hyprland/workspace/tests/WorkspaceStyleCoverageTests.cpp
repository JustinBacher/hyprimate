#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "compositors/hyprland/workspace/WorkspaceStyleList.hpp"

namespace {
    using hyprimate::shader::hyprland::alpha_format;
    using hyprimate::shader::hyprland::drm_bytes_per_pixel;
    static_assert(alpha_format(DRM_FORMAT_ABGR8888) == alpha_format(DRM_FORMAT_XBGR8888));
    static_assert(alpha_format(DRM_FORMAT_XRGB8888) == alpha_format(DRM_FORMAT_ABGR8888));
    static_assert(alpha_format(DRM_FORMAT_ABGR2101010) == alpha_format(DRM_FORMAT_XBGR2101010));
    static_assert(alpha_format(DRM_FORMAT_XRGB2101010) == alpha_format(DRM_FORMAT_ABGR2101010));
    static_assert(alpha_format(DRM_FORMAT_ABGR8888) != alpha_format(DRM_FORMAT_ABGR2101010));
    static_assert(alpha_format(DRM_FORMAT_ABGR8888) != alpha_format(DRM_FORMAT_ARGB8888));
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ABGR16161616F) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_XBGR16161616F) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ARGB16161616F) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_XRGB16161616F) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ABGR16161616) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_XBGR16161616) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ARGB16161616) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_XRGB16161616) == 8);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ABGR8888) == 4);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_XBGR8888) == 4);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_ABGR2101010) == 4);
    static_assert(drm_bytes_per_pixel(DRM_FORMAT_INVALID) == 4);

    // Invalid styles must make coverage false without instantiating KIND/Resources.
    struct IncompleteWorkspaceStyle {};
    static_assert(!hyprimate::workspace::WorkspaceStyleCoverage<
        hyprimate::animation::StyleList<IncompleteWorkspaceStyle>>::valid());

    using hyprimate::shader::WorkspaceCaptureProfile;
    using hyprimate::workspace::workspace_package_style_policy;

    constexpr auto EXPLICIT_LEGACY =
        workspace_package_style_policy(WorkspaceCaptureProfile::Legacy, true, false);
    static_assert(!EXPLICIT_LEGACY.inherit_builtin && !EXPLICIT_LEGACY.use_style_scene &&
                  !EXPLICIT_LEGACY.package_window_planes);

    constexpr auto AUTOMATIC_LEGACY =
        workspace_package_style_policy(WorkspaceCaptureProfile::Legacy, false, false);
    static_assert(AUTOMATIC_LEGACY.inherit_builtin && AUTOMATIC_LEGACY.use_style_scene);

    constexpr auto COVERAGE =
        workspace_package_style_policy(WorkspaceCaptureProfile::WindowCoverage, true, false);
    static_assert(
        !COVERAGE.inherit_builtin && !COVERAGE.use_style_scene && COVERAGE.package_window_planes);

    constexpr auto ITEM_SCENE =
        workspace_package_style_policy(WorkspaceCaptureProfile::SceneStack, true, true);
    static_assert(!ITEM_SCENE.inherit_builtin && ITEM_SCENE.use_style_scene &&
                  ITEM_SCENE.package_window_planes);
}  // namespace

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

    using hyprimate::workspace::prepare_workspace_effect_policy;
    using hyprimate::workspace::workspace_capture_policy_changed;
    using Profile = WorkspaceCaptureProfile;

    // Effective profile/scene matrix for the prepared effect policy. Argument
    // order: (profile, explicit_effect, item_scene, capture_live_layers,
    // automatic_live_layers, native_timing).
    constexpr auto P_LEGACY_AUTO =
        prepare_workspace_effect_policy(Profile::Legacy, false, false, false, false, false);
    static_assert(P_LEGACY_AUTO.inherit_builtin && P_LEGACY_AUTO.use_style_scene &&
                  !P_LEGACY_AUTO.package_window_planes && !P_LEGACY_AUTO.authored &&
                  !P_LEGACY_AUTO.live_layers && !P_LEGACY_AUTO.native_timing &&
                  !P_LEGACY_AUTO.item_scene);
    constexpr auto P_LEGACY_AUTO_ITEM =
        prepare_workspace_effect_policy(Profile::Legacy, false, true, false, false, false);
    static_assert(P_LEGACY_AUTO_ITEM.inherit_builtin && P_LEGACY_AUTO_ITEM.use_style_scene &&
                  P_LEGACY_AUTO_ITEM.item_scene && !P_LEGACY_AUTO_ITEM.package_window_planes);
    constexpr auto P_LEGACY_EXPLICIT =
        prepare_workspace_effect_policy(Profile::Legacy, true, false, false, false, false);
    static_assert(!P_LEGACY_EXPLICIT.inherit_builtin && !P_LEGACY_EXPLICIT.use_style_scene &&
                  !P_LEGACY_EXPLICIT.package_window_planes && !P_LEGACY_EXPLICIT.authored);
    constexpr auto P_LEGACY_EXPLICIT_ITEM =
        prepare_workspace_effect_policy(Profile::Legacy, true, true, false, false, false);
    static_assert(!P_LEGACY_EXPLICIT_ITEM.inherit_builtin &&
                  P_LEGACY_EXPLICIT_ITEM.use_style_scene &&
                  !P_LEGACY_EXPLICIT_ITEM.package_window_planes);
    constexpr auto P_COMPOSITE_AUTO =
        prepare_workspace_effect_policy(Profile::Composite, false, false, false, false, false);
    static_assert(!P_COMPOSITE_AUTO.inherit_builtin && !P_COMPOSITE_AUTO.use_style_scene &&
                  !P_COMPOSITE_AUTO.package_window_planes && P_COMPOSITE_AUTO.authored);
    constexpr auto P_COMPOSITE_EXPLICIT_ITEM =
        prepare_workspace_effect_policy(Profile::Composite, true, true, false, false, false);
    static_assert(!P_COMPOSITE_EXPLICIT_ITEM.inherit_builtin &&
                  P_COMPOSITE_EXPLICIT_ITEM.use_style_scene &&
                  !P_COMPOSITE_EXPLICIT_ITEM.package_window_planes);
    constexpr auto P_COVERAGE =
        prepare_workspace_effect_policy(Profile::WindowCoverage, true, false, true, true, true);
    static_assert(!P_COVERAGE.inherit_builtin && !P_COVERAGE.use_style_scene &&
                  P_COVERAGE.package_window_planes && P_COVERAGE.authored &&
                  !P_COVERAGE.live_layers && P_COVERAGE.native_timing);
    constexpr auto P_STACK =
        prepare_workspace_effect_policy(Profile::SceneStack, false, false, false, false, false);
    static_assert(!P_STACK.inherit_builtin && !P_STACK.use_style_scene &&
                  P_STACK.package_window_planes && P_STACK.authored && !P_STACK.live_layers);
    constexpr auto P_STACK_ITEM =
        prepare_workspace_effect_policy(Profile::SceneStack, true, true, false, false, false);
    static_assert(!P_STACK_ITEM.inherit_builtin && P_STACK_ITEM.use_style_scene &&
                  P_STACK_ITEM.package_window_planes && P_STACK_ITEM.item_scene);

    // Live layers require SceneStack plus a capture or automatic source.
    static_assert(
        prepare_workspace_effect_policy(Profile::SceneStack, true, false, true, false, false)
            .live_layers);
    static_assert(
        prepare_workspace_effect_policy(Profile::SceneStack, false, false, false, true, false)
            .live_layers);
    // Native timing requires an authored (non-Legacy) profile.
    static_assert(
        !prepare_workspace_effect_policy(Profile::Legacy, false, false, false, false, true)
            .native_timing);
    static_assert(
        prepare_workspace_effect_policy(Profile::SceneStack, false, false, false, false, true)
            .native_timing);

    // A fresh policy is the automatic Legacy policy Impl started from.
    static_assert(hyprimate::workspace::WorkspaceEffectPolicy{} == P_LEGACY_AUTO);

    // Capture invalidation tracks profile/inherit/live/item only: a
    // native-timing-only relatch must not invalidate captures.
    static_assert(!workspace_capture_policy_changed(P_STACK, P_STACK));
    static_assert(!workspace_capture_policy_changed(P_STACK,
        prepare_workspace_effect_policy(Profile::SceneStack, false, false, false, false, true)));
    static_assert(workspace_capture_policy_changed(P_STACK, P_LEGACY_AUTO));
    static_assert(workspace_capture_policy_changed(P_LEGACY_AUTO,
        prepare_workspace_effect_policy(Profile::Legacy, true, false, false, false, false)));
    static_assert(workspace_capture_policy_changed(P_STACK,
        prepare_workspace_effect_policy(Profile::SceneStack, false, false, true, false, false)));
    static_assert(workspace_capture_policy_changed(P_STACK, P_STACK_ITEM));

    // Fresh style capabilities: no travel or planes yet, standard stall limit.
    constexpr hyprimate::workspace::WorkspaceStyleCapabilities DEFAULT_CAPS{};
    static_assert(DEFAULT_CAPS.scene.travel == nullptr);
    static_assert(DEFAULT_CAPS.scene.max_frame_gap == hyprimate::STALL_SECONDS);
    static_assert(!DEFAULT_CAPS.scene.individual_windows && !DEFAULT_CAPS.scene.native_hud &&
                  !DEFAULT_CAPS.scene.uses_previews);
    static_assert(!DEFAULT_CAPS.planes.layered && !DEFAULT_CAPS.planes.window_planes &&
                  !DEFAULT_CAPS.planes.uses_wallpaper && !DEFAULT_CAPS.planes.native_direction);
}  // namespace

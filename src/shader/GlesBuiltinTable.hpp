#pragma once

// Single source of truth for built-in shader uniform metadata and gating rules
// shared between the ES 3.x path (GlesProgram.cpp) and the ES 2.0 direct raster
// path (Gles2RasterExecution.cpp). Both paths index into UniformCount slots in
// identical order so adding a built-in cannot drift between backends.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <GLES3/gl3.h>

#include "gl/Gles2Sidecar.h"
#include "shader/GlesRuntimePrivate.hpp"

namespace hyprimate::shader::gles_detail {

    struct BuiltinUniformSpec {
        std::string_view name;
        GLenum gl_type;
        std::int32_t scalar_type;
        std::uint32_t components;
        std::uint32_t columns;
        std::size_t slot;
        bool es2_direct_servable;
    };

    inline constexpr std::array<BuiltinUniformSpec, UniformCount> BUILTIN_UNIFORMS{{
        {"hypr_progress", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Progress, true},
        {"hypr_elapsed", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Elapsed, true},
        {"hypr_delta", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Delta, true},
        {"hypr_duration", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Duration, true},
        {"hypr_scale", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Scale, true},
        {"hypr_size", GL_FLOAT_VEC2, HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, SizeXY, true},
        {"hypr_target_size", GL_FLOAT_VEC2, HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, TargetSize, true},
        {"hypr_pointer", GL_FLOAT_VEC2, HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, Pointer, true},
        {"hypr_seed", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, Seed, true},
        {"hypr_source_uv", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, SourceUV, true},
        {"hypr_domain", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, Domain, true},
        {"hypr_physical_origin",
            GL_FLOAT_VEC2,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            2,
            1,
            PhysicalOrigin,
            false},
        {"hypr_physical_source",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            PhysicalSource,
            false},
        {"hypr_event", GL_INT, HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, EventID, true},
        {"hypr_pointer_valid", GL_BOOL, HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, PointerValid, true},
        {"hypr_fullscreen", GL_BOOL, HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, Fullscreen, true},
        {"hypr_iteration", GL_INT, HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, Iteration, true},
        {"hypr_iterations", GL_INT, HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, Iterations, true},
        {"hypr_destination_uv",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            DestinationUV,
            true},
        {"hypr_geometry", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, Geometry, true},
        {"hypr_previous_geometry",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            PreviousGeometry,
            true},
        {"hypr_velocity", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, Velocity, true},
        {"hypr_direction", GL_FLOAT, HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, Direction, true},
        {"hypr_held", GL_BOOL, HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, Held, true},
        {"hypr_settling", GL_BOOL, HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, Settling, true},
        {"hypr_blur_mask", GL_BOOL, HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BlurMask, true},
        {"hypr_output_size", GL_FLOAT_VEC2, HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, OutputSize, true},
        {"hypr_output_origin",
            GL_FLOAT_VEC2,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            2,
            1,
            OutputOrigin,
            true},
        {"hypr_output_rect", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, OutputRect, true},
        {"hypr_wallpaper_uv", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, OriginalUV, true},
        {"hypr_wallpaper_original_available",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            OriginalAvailable,
            true},
        {"hypr_wallpaper_processed_available",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            ProcessedAvailable,
            true},
        {"hypr_environment_state_available",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            StateAvailable,
            true},
        {"hypr_disturbances_available",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            DisturbancesAvailable,
            true},
        {"hypr_interaction_count",
            GL_INT,
            HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
            1,
            1,
            InteractionCount,
            true},
        {"hypr_workspace_live_mix",
            GL_FLOAT_VEC2,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            2,
            1,
            WorkspaceLiveMix,
            true},
        {"hypr_workspace_same_wallpaper",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            WorkspaceSameWallpaper,
            true},
        {"hypr_snapshot_backing",
            GL_INT_VEC2,
            HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
            2,
            1,
            SnapshotBacking,
            true},
        {"hypr_snapshot_crop_origin",
            GL_INT_VEC2,
            HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
            2,
            1,
            SnapshotCropOrigin,
            true},
        {"hypr_snapshot_rect",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            SnapshotRect,
            true},
        {"hypr_window_body", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, WindowBody, true},
        {"hypr_window_goal_body",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            WindowGoalBody,
            true},
        {"hypr_window_cursor",
            GL_FLOAT_VEC2,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            2,
            1,
            WindowCursor,
            true},
        {"hypr_window_cursor_valid",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            WindowCursorValid,
            true},
        {"hypr_drag_velocity",
            GL_FLOAT_VEC2,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            2,
            1,
            DragVelocity,
            true},
        {"hypr_drag_velocity_valid",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            DragVelocityValid,
            true},
        {"hypr_lower_scene_available",
            GL_BOOL,
            HYPRIMATE_GLES2_SCALAR_BOOLEAN,
            1,
            1,
            LowerSceneAvailable,
            true},
        {"hypr_lower_scene_uv",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            LowerSceneUV,
            true},
        {"hypr_window_rounding",
            GL_FLOAT,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            1,
            1,
            WindowRounding,
            true},
        {"hypr_window_radii", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, WindowRadii, true},
        {"hypr_window_rounding_power",
            GL_FLOAT,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            1,
            1,
            WindowRoundingPower,
            true},
        {"hypr_scene_projection",
            GL_FLOAT_MAT4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            4,
            SceneProjection,
            true},
        {"hypr_scene_inverse",
            GL_FLOAT_MAT4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            4,
            SceneInverse,
            true},
        {"hypr_scene_from", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, SceneFrom, true},
        {"hypr_scene_to", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, SceneTo, true},
        {"hypr_scene_camera", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, SceneCamera, true},
        {"hypr_scene_origin", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, SceneOrigin, true},
        {"hypr_scene_options",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            SceneOptions,
            true},
        {"hypr_item_transform",
            GL_FLOAT_MAT4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            4,
            ItemTransform,
            false},
        {"hypr_item_geometry",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            ItemGeometry,
            false},
        {"hypr_item_material",
            GL_FLOAT_VEC4,
            HYPRIMATE_GLES2_SCALAR_FLOAT,
            4,
            1,
            ItemMaterial,
            false},
        {"hypr_item_tint", GL_FLOAT_VEC4, HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, ItemTint, false},
    }};

    [[nodiscard]] inline const BuiltinUniformSpec *find_builtin_uniform(
        std::string_view name) noexcept {
        const auto found = std::ranges::find(BUILTIN_UNIFORMS, name, &BuiltinUniformSpec::name);
        return found == BUILTIN_UNIFORMS.end() ? nullptr : &*found;
    }

    // Shared policy gate for built-in uniforms. `es2_direct_raster` rejects
    // slots that have no value source on the GLES 2.0 direct raster path and
    // prefixes diagnostics with `prefix + uniform`.
    [[nodiscard]] inline std::expected<void, std::string> gate_builtin_uniform(std::size_t slot,
        const Package &package,
        const Pass &pass,
        bool es2_direct_raster,
        std::string_view prefix = {},
        std::string_view uniform = {}) {
        const auto reject = [&](std::string_view es3_msg, std::string_view es2_suffix) {
            if (es2_direct_raster)
                return std::unexpected(
                    std::string{prefix} + std::string{uniform} + std::string{es2_suffix});
            return std::unexpected(std::string{es3_msg});
        };
        if (es2_direct_raster && !BUILTIN_UNIFORMS[slot].es2_direct_servable)
            return reject("", " has no direct-raster value source");
        if ((slot == WorkspaceLiveMix || slot == WorkspaceSameWallpaper) &&
            (package.workspace_capture.profile != WorkspaceCaptureProfile::SceneStack ||
                (!es2_direct_raster && (pass.phase != Phase::Render || pass.transform_feedback))))
            return reject("workspace metadata requires a scene_stack raster render pass",
                " requires a scene_stack raster render pass");
        if (slot >= SnapshotBacking && slot <= DragVelocityValid && !package.window_lifecycle)
            return reject("window input and snapshot uniforms require window lifecycle",
                " requires window lifecycle");
        if ((slot == LowerSceneAvailable || slot == LowerSceneUV) &&
            (!package.window_lifecycle || pass.phase != Phase::Render || pass.transform_feedback ||
                pass.outputs.empty() || pass.outputs.front().kind != ResourceKind::Output))
            return reject("lower scene requires a window color raster pass",
                " requires a window color raster pass");
        if (slot >= SceneProjection &&
            (package.workspace_capture.scene != WorkspaceScene::ItemCards ||
                (!es2_direct_raster && (pass.phase != Phase::Render || pass.transform_feedback))))
            return reject("scene uniforms require a workspace scene raster pass",
                " requires a workspace scene raster pass");
        if (!es2_direct_raster && (slot == PhysicalOrigin || slot == PhysicalSource) &&
            (pass.phase != Phase::Render || pass.transform_feedback || pass.outputs.empty() ||
                pass.outputs.front().kind != ResourceKind::Output))
            return reject("physical window coordinates require a final raster output pass", "");
        return {};
    }

}  // namespace hyprimate::shader::gles_detail

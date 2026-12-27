#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "shader/GlesRuntime.hpp"
#include "workspace/WorkspaceJourney.hpp"

namespace hyprimate::workspace {
    // Per-output storage for the synchronous, non-owning scene input leases.
    // The capture banks and preview inventory remain pinned by the caller.
    struct WorkspacePackageScene {
        shader::WorkspaceSceneInputs inputs;
        std::vector<shader::WorkspaceSceneItem> previews;
        std::vector<shader::WorkspaceSceneItem> foreground;
        // Inventory texels and scratch for prepare_workspace_scene(); capacity is reused across
        // frames.
        std::vector<std::array<float, 4>> inventory;
        std::vector<const JourneyEndpoint *> inventory_endpoints;
        std::vector<std::size_t> inventory_order;
    };
}  // namespace hyprimate::workspace

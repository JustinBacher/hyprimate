#pragma once

#include <string>

#include "SwarmRenderer.hpp"
#include "window/WindowAnimationFacts.hpp"
#include "window/swarm/Swarm.hpp"

class CHyprAnimationCanvas;

struct SSwarmNativeReferenceState {
    hyprimate::Swarm swarm;
    std::string creature;
    SSwarmMeshes meshes;
    SSwarmMeshes scratch_meshes;
};

// The private acceptance probe drives the simulation itself and delegates only the draw.
bool draw_swarm_native_reference(SSwarmNativeReferenceState &state,
    const hyprimate::animation::Draw<CHyprAnimationCanvas> &draw,
    CSwarmSprites &sprites);

#pragma once

#include <functional>

#include "WindowAnimationCore.hpp"
#include "perf/Diagnostics.hpp"
#include "perf/LiveProfiler.hpp"

namespace hyprimate::animation {
    // A mesh may span the visual cache's buffers. Keep the exclusive mesh loan
    // through submission and never use the cache after a hook supersedes the
    // logical owner, even though physical disposal is deferred by the loan.
    template <class Style, MeshWindowPort Port, class State, class Resources>
    bool submit_borrowed_window_mesh(Port &port,
        Handle handle,
        const WindowAnimationCore::DrawLease &mesh_loan,
        State &state,
        Resources &resources,
        const Draw<typename Port::Canvas> &draw,
        perf::Key profile,
        std::function_ref<bool()> current) {
        using Canvas = typename Port::Canvas;
        using Vertex = typename Canvas::Vertex;
        const auto live = [&] { return mesh_loan.mesh_access(handle) && current(); };
        if (!live()) return false;
        auto &cache = port.visual_cache(handle);
        if (!live()) return false;
        const auto pass = draw.canvas->pass();
        if (!live()) return false;
        auto &buffers = pass == PassKind::Live ? cache.buffers : cache.scratch_buffers;
        if (perf::enabled()) {
            perf::resource_sample(profile,
                sizeof(state) + (buffers.window.capacity() + buffers.under.capacity() +
                                    buffers.shade.capacity()) *
                                    sizeof(Vertex),
                0);
        }
        const bool indexed = false;
        if constexpr (requires { Canvas::indexed_meshes(); }) indexed = Canvas::indexed_meshes();
        if (!live()) return false;
        const MeshTarget<Vertex> target{draw.source,
            draw.output,
            draw.image_origin,
            draw.image_size,
            draw.scale,
            &buffers,
            indexed};
        const auto mesh = [&] {
            HYPRIMATE_CPU_SCOPE((perf::Key{perf::Domain::Window, "sheet", "mesh-fill"}));
            return Style::mesh(state, target, resources);
        }();
        return live() && draw.canvas->submit_mesh(mesh, draw);
    }
}  // namespace hyprimate::animation

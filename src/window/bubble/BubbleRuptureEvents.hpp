#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "window/bubble/Bubble.hpp"

namespace hyprimate::detail {
    struct BurstEvent {
        Vec3 position{};
        double time = 0;
        std::uint32_t id = 0;
    };

    // Entries in the bounded fully-associative collapse cache (BubbleRuptureEvents.cpp).
    inline constexpr std::size_t K_BUBBLE_COLLAPSE_CACHE_ENTRIES = 8;

    // Exact compact key for one surface's collapse events: every field the candidate/merge
    // math reads, and no others. `spherical` is explicit now that both kinds share one pool
    // (it used to select the slot). A hole's radius/amplitude are re-derived inside collapse
    // (radius_at from start+speed; onset amplitude overwrites before the boundary read) and
    // rim/precursor/clock are never read there, so keying those frame-advancing fields would
    // miss on every frame. Storage is fixed: eight entries of at most 600 bytes (below) stay
    // under 5 KiB per thread against the 32 MiB WASI guest limit, with no allocation or growth.
    struct CollapseKey {
        struct Hole {
            Vec3 centre{};
            double start = 0;
            std::array<double, 4> phase{};
        };
        Vec2 half_size{};
        double speed = 0;
        std::size_t hole_count = 0;
        bool spherical = false;
        std::array<Hole, K_BUBBLE_HOLES> holes{};
    };

    struct CollapseCache {
        CollapseKey key{};
        Vec3 position{};
        double time = 0;
        std::array<BurstEvent, K_BUBBLE_MAX_MERGES> merges{};
        std::size_t merge_count = 0;
        bool valid = false;
    };
    static_assert(sizeof(CollapseCache) <= 600);

    // The returned reference aliases a thread-local cache entry; consume it before relying
    // on it across further collapse misses (existing callers use it within the call).
    const CollapseCache &collapse(const BubbleSurface &surface);
}  // namespace hyprimate::detail

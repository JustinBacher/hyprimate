#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "Check.hpp"
#include "workspace/WorkspaceIdentity.hpp"
#include "workspace/WorkspaceTurn.hpp"
#include "workspace/planet_hop/PlanetScene.hpp"

using namespace hyprimate::workspace::planet_hop;
using hyprimate::workspace::JourneyEndpoint;

namespace {
    bool close(double first, double second, double tolerance = 1e-5) {
        return std::abs(first - second) < tolerance;
    }
    bool close(Vec3 first, Vec3 second, double tolerance = 1e-5) {
        return close(first.x, second.x, tolerance) && close(first.y, second.y, tolerance) &&
               close(first.z, second.z, tolerance);
    }
    double length(Vec3 value) {
        return std::hypot(value.x, value.y, value.z);
    }
    std::array<double, 4> transform(
        const std::array<float, 16> &matrix, std::array<double, 4> point) {
        std::array<double, 4> result{};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                result[row] += matrix[(column * 4) + row] * point[column];
            }
        }
        return result;
    }
    JourneyEndpoint numbered(std::int64_t identity, std::uint32_t number, std::uint32_t rank) {
        return {.identity = identity,
            .numbered = number,
            .special = false,
            .logical_order = rank,
            .placement = static_cast<std::uint64_t>(number) * 2};
    }
}  // namespace

namespace planet_scene_layout_tests {
    void layouts_are_deterministic_and_locked() {
        const auto first = numbered(11, 1, 0);
        const auto last = numbered(99, 1000000, 2);
        SceneOptions options;
        CHECK(close(make_journey(first, last, options).source_center, {}));
        CHECK(close(make_journey(first, last, options).destination_center, {4, 0, 0}));
        options.planet_layout = Layout::SolarSystem;
        const auto solar = layout_position(first, options);
        auto changed_rank = first;
        changed_rank.logical_order = 100;
        CHECK(close(solar, layout_position(changed_rank, options)));
        CHECK(close(solar, make_journey(first, last, options).source_center));
        CHECK(close(solar, make_journey(last, first, options).destination_center));
        options.planet_layout = Layout::Focused;
        const auto journey = make_journey(first, last, options);
        CHECK(close(journey.source_center, {}));
        CHECK(close(journey.destination_center, {4, 0, 0}));
        CHECK(close(make_journey(last, first, options).destination_center, {-4, 0, 0}));
        CHECK(close(make_journey(first, first, options).source_center,
            make_journey(first, first, options).destination_center));
        for (double const progress : {0., .1, .5, .9, 1.}) {
            const auto frame = evaluate(journey, progress, 16. / 9);
            CHECK(close(Vec3{frame.source_center.x + frame.world_origin.x,
                            frame.source_center.y + frame.world_origin.y,
                            frame.source_center.z + frame.world_origin.z},
                journey.source_center));
            CHECK(close(Vec3{frame.destination_center.x + frame.world_origin.x,
                            frame.destination_center.y + frame.world_origin.y,
                            frame.destination_center.z + frame.world_origin.z},
                journey.destination_center));
        }
        for (auto const layout :
            {Layout::Focused, Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            options.planet_layout = layout;
            const JourneyEndpoint named{.identity = std::numeric_limits<std::int64_t>::min(),
                .numbered = {},
                .special = false,
                .logical_order = 0};
            const auto center = layout_position(named, options);
            CHECK(std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z));
            CHECK(close(center, layout_position(named, options)));
        }
    }

    void topology_scope_and_geometry_are_independent() {
        auto from = numbered(1, 1, 0);
        from.owner = 10;
        from.monitor_width = 1920;
        from.monitor_height = 1080;
        auto to = numbered(2, 2, 1);
        to.owner = 20;
        to.monitor_x = 1920;
        to.monitor_width = 1280;
        to.monitor_height = 720;
        auto local = numbered(3, 3, 2);
        local.owner = 10;
        auto other_involved = numbered(4, 4, 3);
        other_involved.owner = 20;
        auto uninvolved = numbered(5, 5, 4);
        uninvolved.owner = 30;
        auto special = uninvolved;
        special.special = true;
        for (const auto layout :
            {Layout::Focused, Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            CHECK(scene_member(from, from, to, layout));
            CHECK(scene_member(to, from, to, layout));
            CHECK(!scene_member(special, from, to, layout));
            CHECK(scene_member(local, from, to, layout) == (layout != Layout::Focused));
            CHECK(scene_member(other_involved, from, to, layout) == (layout != Layout::Focused));
            CHECK(scene_member(uninvolved, from, to, layout) ==
                  (layout == Layout::All || layout == Layout::SolarSystem));
            CHECK(scene_member(local, to, from, layout) == scene_member(local, from, to, layout));
        }
        CHECK(!scene_member(other_involved, from, local, Layout::Monitor));
        auto special_source = from;
        special_source.special = true;
        CHECK(scene_member(special, special_source, to, Layout::All));
        CHECK(!scene_member(special, special_source, to, Layout::Monitor));
        for (const auto layout : {Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            SceneOptions options;
            options.planet_layout = layout;
            const auto journey = make_journey(from, to, options);
            CHECK(close(journey.source_center, layout_position(from, options)));
            CHECK(close(journey.destination_center, layout_position(to, options)));
            auto recreated = from;
            recreated.identity = 999;
            recreated.logical_order = 999;
            CHECK(close(layout_position(recreated, options), journey.source_center));
            uninvolved.monitor_x = -4000;
            CHECK(close(layout_position(from, options), journey.source_center));
            auto moved = from;
            moved.owner = 20;
            moved.monitor_x = 1920;
            CHECK(!close(layout_position(moved, options), journey.source_center));
        }
        SceneOptions all;
        all.planet_layout = Layout::All;
        auto same_slot = from;
        same_slot.monitor_x = to.monitor_x;
        same_slot.monitor_y = to.monitor_y;
        CHECK(layout_position(same_slot, all).x > layout_position(from, all).x);
        same_slot.monitor_y = -720;
        CHECK(layout_position(same_slot, all).y > layout_position(from, all).y);
        CHECK(std::abs(layout_position(to, all).z) <= 2);
        const hyprimate::workspace::TurnComposition<int> composition{.identity = 1,
            .workspace = 1,
            .numbered = std::nullopt,
            .owner = 10,
            .monitor_x = 1920,
            .monitor_y = -1080,
            .monitor_width = 1920,
            .monitor_height = 1080};
        CHECK(composition.endpoint().owner == 10);
        CHECK(composition.endpoint().monitor_y == -1080);
        CHECK(composition.endpoint().monitor_width == 1920);
    }

    void projected_topology_preserves_native_handoff() {
        for (const auto layout : {Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            for (const double aspect : {.6, 1., 16. / 9, 2.4}) {
                SceneOptions options;
                options.planet_layout = layout;
                auto from = numbered(1, 1, 0);
                auto to = numbered(3, 3, 1);
                from.owner = to.owner = 10;
                from.monitor_width = to.monitor_width = 1920;
                from.monitor_height = to.monitor_height = 1080;
                std::array<JourneyEndpoint, 5> inventory{};
                constexpr std::array<std::uint32_t, 5> numbers{2, 4, 5, 6, 7};
                for (std::size_t index = 0; index < inventory.size(); ++index) {
                    inventory[index] = numbered(numbers[index], numbers[index], 0);
                    inventory[index].owner = index % 2 == 0 ? 10 : 20;
                    inventory[index].monitor_x = index % 2 == 0 ? 0 : 1920;
                    inventory[index].monitor_width = index % 2 == 0 ? 1920 : 1280;
                    inventory[index].monitor_height = index % 2 == 0 ? 1080 : 720;
                }
                inventory.back().numbered.reset();
                inventory.back().placement = 65;
                const auto journey = make_journey(from, to, options, aspect);
                const auto relative = [](Vec3 position, const Frame &frame) {
                    return Vec3{position.x - frame.world_origin.x,
                        position.y - frame.world_origin.y,
                        position.z - frame.world_origin.z};
                };
                for (const double progress : {0., .08, .92, 1.}) {
                    const auto frame = evaluate(journey, progress, aspect);
                    const auto native =
                        progress < .5 ? frame.source_center : frame.destination_center;
                    CHECK(!neighbor_visible(frame, {native.x, native.y, native.z + 1.5}, .75));
                    CHECK(neighbor_visible(frame, {native.x, native.y, native.z - 3}, .75));
                    for (const auto &endpoint : inventory) {
                        const auto anchor = layout_position(endpoint, options, aspect);
                        CHECK(close(
                            anchor, layout_position(endpoint, options, aspect == .6 ? 2.4 : .6)));
                        const auto center = relative(anchor, frame);
                        if (!neighbor_visible(frame, center, .75)) {
                            continue;
                        }
                        const auto clip =
                            transform(frame.view_projection, {center.x, center.y, center.z, 1});
                        const auto nativeClip =
                            transform(frame.view_projection, {native.x, native.y, native.z, 1});
                        CHECK(clip[3] >= nativeClip[3] || clip[3] <= 0 ||
                              std::abs(clip[0]) > clip[3] || std::abs(clip[1]) > clip[3]);
                    }
                }
                unsigned revealed = 0;
                for (const auto &endpoint : inventory) {
                    bool visible = false;
                    for (int sample = 32; sample <= 68; ++sample) {
                        const double progress = sample / 100.;
                        const auto frame = evaluate(journey, progress, aspect);
                        const auto center =
                            relative(layout_position(endpoint, options, aspect), frame);
                        const auto clip =
                            transform(frame.view_projection, {center.x, center.y, center.z, 1});
                        visible = visible || (clip[3] > 0 && std::abs(clip[0]) < clip[3] &&
                                                 std::abs(clip[1]) < clip[3]);
                    }
                    revealed += static_cast<unsigned>(visible);
                }
                CHECK(revealed >= 1);  // Local workspace 2 is on the actual orbital leg.
            }
        }
    }

    void origin_and_named_handoffs_have_no_foreground_inventory() {
        constexpr std::array<std::uint64_t, 7> slots{0, 2, 4, 6, 65, 127, 255};
        constexpr std::array<Vec3, 7> samples{Vec3{},
            Vec3{.x = 1},
            Vec3{.x = -1},
            Vec3{.y = 1},
            Vec3{.y = -1},
            Vec3{.z = 1},
            Vec3{.z = -1}};
        const auto endpoint = [](std::uint64_t slot) {
            return JourneyEndpoint{.identity = static_cast<std::int64_t>(slot + 1),
                .placement = slot,
                .owner = 1,
                .monitor_width = 1920,
                .monitor_height = 1080};
        };
        constexpr double aspect = 16. / 9;
        constexpr double radiusValue = .75;
        for (const auto layout : {Layout::Monitor, Layout::All, Layout::SolarSystem}) {
            SceneOptions options;
            options.planet_layout = layout;
            for (const auto source : {0ULL, 65ULL, 255ULL}) {
                const auto journey = make_journey(endpoint(source), endpoint(4), options, aspect);
                for (const double progress : {0., 1.}) {
                    const auto frame = evaluate(journey, progress, aspect);
                    const auto native =
                        progress == 0 ? frame.source_center : frame.destination_center;
                    const auto desktop = transform(
                        frame.view_projection, {native.x, native.y, native.z + frame.radius, 1});
                    for (const auto slotValue : slots) {
                        if (slotValue == source || slotValue == 4) {
                            continue;
                        }
                        const auto world = layout_position(endpoint(slotValue), options, aspect);
                        const Vec3 center{world.x - frame.world_origin.x,
                            world.y - frame.world_origin.y,
                            world.z - frame.world_origin.z};
                        if (!neighbor_visible(frame, center, radiusValue)) {
                            continue;
                        }
                        for (const auto sample : samples) {
                            const auto clip = transform(frame.view_projection,
                                {center.x + (sample.x * radiusValue * aspect),
                                    center.y + (sample.y * radiusValue),
                                    center.z + (sample.z * radiusValue),
                                    1});
                            const bool onscreen = clip[3] > 0 && std::abs(clip[0]) < clip[3] &&
                                                  std::abs(clip[1]) < clip[3];
                            CHECK(!onscreen || clip[2] / clip[3] >= desktop[2] / desktop[3]);
                        }
                    }
                }
            }
        }
    }

    void solar_packing_has_no_overlap() {
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        options.planet_separation = .1;  // The physical non-intersection bound wins.
        options.elevation = .2;
        std::array<Vec3, 256> centers{};
        for (std::size_t index = 0; index < centers.size(); ++index) {
            centers[index] = layout_position(
                numbered(
                    static_cast<std::int64_t>(index + 1), static_cast<std::uint32_t>(index + 1), 0),
                options);
            for (std::size_t previous = 0; previous < index; ++previous) {
                CHECK(length({centers[index].x - centers[previous].x,
                          centers[index].y - centers[previous].y,
                          0}) >= 2.4 - 1e-5);
            }
        }
        const std::array<std::uint32_t, 6> extremes{
            0, 1, 2, UINT32_MAX - 2, UINT32_MAX - 1, UINT32_MAX};
        for (std::size_t index = 0; index < extremes.size(); ++index) {
            const auto first = layout_position(
                numbered(INT64_MIN + static_cast<std::int64_t>(index), extremes[index], 0),
                options);
            for (std::size_t previous = 0; previous < index; ++previous) {
                const auto second = layout_position(
                    numbered(
                        INT64_MIN + static_cast<std::int64_t>(previous), extremes[previous], 0),
                    options);
                CHECK(length({first.x - second.x, first.y - second.y, 0}) >= 2.4 - 1e-4);
            }
        }
    }

    void solar_paths_preserve_gaps_and_reveal_real_intermediates() {
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        const auto first = numbered(1, 1, 0);
        const auto fifth = numbered(5, 5, 2);
        for (double const aspect : {.6, 1., 16. / 9, 2.4}) {
            const auto journey = make_journey(first, fifth, options, aspect);
            CHECK(close(journey.destination_center, layout_position(fifth, options, aspect)));
            auto changed_rank = fifth;
            changed_rank.logical_order = 900;
            CHECK(
                close(layout_position(changed_rank, options, aspect), journey.destination_center));
            const auto reverse = make_journey(fifth, first, options, aspect);
            CHECK(close(reverse.source_center, journey.destination_center));
            CHECK(close(reverse.destination_center, journey.source_center));
            const auto mid = evaluate(journey, .5, aspect);
            CHECK(std::hypot(mid.camera_position.x, mid.camera_position.y) > 1);
            CHECK(std::abs(journey.destination_center.z - journey.source_center.z) > .01);
            CHECK(std::abs(journey.destination_center.y - journey.source_center.y) > 1);
            // Common 1 -> 3 flight reveals the actual nearby workspace 2 at a
            // readable scale. Orbital numeric intermediates are not a row.
            const auto local = make_journey(first, numbered(3, 3, 2), options, aspect);
            const auto anchor = layout_position(numbered(2, 2, 1), options, aspect);
            bool visible = false;
            for (int sample = 32; sample <= 68; ++sample) {
                const auto frame = evaluate(local, sample / 100., aspect);
                const auto clip = transform(frame.view_projection,
                    {anchor.x - frame.world_origin.x,
                        anchor.y - frame.world_origin.y,
                        anchor.z - frame.world_origin.z,
                        1});
                visible = visible || (clip[3] > 0 && std::abs(clip[0]) < clip[3] &&
                                         std::abs(clip[1]) < clip[3] &&
                                         720 * 2.414213562373095 * .75 / clip[3] >= 30);
                CHECK(frame.camera_position.z < 40);
            }
            CHECK(visible);
            for (double const progress : {0., 1.}) {
                const auto frame = evaluate(journey, progress, aspect);
                CHECK(close(frame.camera_position, {0, 0, frame.radius + 2.414213562373095}));
                const auto center = progress == 0 ? frame.source_center : frame.destination_center;
                const auto clip =
                    transform(frame.view_projection, {aspect, 1, center.z + frame.radius, 1});
                CHECK(close(clip[0] / clip[3], 1));
                CHECK(close(clip[1] / clip[3], 1));
            }
            const auto forward = evaluate(journey, .43, aspect);
            (void)evaluate(journey, .71, aspect);
            const auto reversed = evaluate(journey, .43, aspect);
            CHECK(forward.view_projection == reversed.view_projection);
            CHECK(close(forward.world_origin, reversed.world_origin));
        }
        CHECK(close(layout_position(fifth, options, (2560. / 1.5) / (1440. / 1.5)),
            layout_position(fifth, options, 2560. / 1440.)));
        const auto wide = layout_position(fifth, options, 2);
        CHECK(close(wide, layout_position(fifth, options, 1)));
        options.solar_vertical_spread = 0;
        const auto base = layout_position(fifth, options);
        options.solar_vertical_spread = 1;
        CHECK(close(layout_position(fifth, options).y, base.y * 2));
    }

    void named_solar_cells_are_local_stable_and_disjoint() {
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        options.planet_separation = .1;
        std::array<Vec3, 128> centers{};
        for (double const spread : {0., .65, 4.}) {
            options.solar_vertical_spread = spread;
            for (std::size_t index = 0; index < centers.size(); ++index) {
                JourneyEndpoint endpoint{.identity = INT64_MIN + static_cast<std::int64_t>(index),
                    .numbered = {},
                    .special = index % 2 == 0,
                    .logical_order = 1000,
                    .placement = (index * 2) + 1};
                centers[index] = layout_position(endpoint, options, 1.8);
                endpoint.identity = static_cast<std::int64_t>(index);
                endpoint.logical_order = 0;
                CHECK(close(centers[index], layout_position(endpoint, options, 1.8)));
                CHECK(length(centers[index]) < 500);  // Bounded by orbit radius, not lifetime ID.
                for (std::size_t previous = 0; previous < index; ++previous) {
                    CHECK(length({centers[index].x - centers[previous].x,
                              centers[index].y - centers[previous].y,
                              centers[index].z - centers[previous].z}) >= 2.4 - 1e-5);
                }
                const auto zero = layout_position(numbered(0, 0, 0), options, 1.8);
                CHECK(length({centers[index].x - zero.x,
                          centers[index].y - zero.y,
                          centers[index].z - zero.z}) >= 2.4 - 1e-5);
            }
        }
        const JourneyEndpoint named{.identity = 20, .placement = 17};
        options.solar_vertical_spread = 0;
        const auto flat = layout_position(named, options);
        options.solar_vertical_spread = .65;
        CHECK(std::abs(layout_position(named, options).y - flat.y) > .1);
        const JourneyEndpoint extremeSpecial{
            .identity = INT64_MIN, .special = true, .placement = UINT64_MAX};
        const auto extreme = make_journey(named, extremeSpecial, options, 1.8);
        for (double const progress : {0., .2, .32, .5, .68, .8, 1.}) {
            const auto frame = evaluate(extreme, progress, 1.8);
            CHECK(std::isfinite(frame.world_origin.x) && std::isfinite(frame.world_origin.y) &&
                  std::isfinite(frame.world_origin.z));
            CHECK(frame.camera_position.z < 150);
            for (auto const value : frame.view_projection) {
                CHECK(std::isfinite(value));
            }
        }
    }

    void distant_planets_keep_stable_coordinates_and_framing() {
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        const auto first = numbered(1, 1, 0);
        const auto distant = numbered(INT64_MAX, UINT32_MAX, 1);
        const auto journey = make_journey(first, distant, options);
        CHECK(close(journey.destination_center, layout_position(distant, options)));
        CHECK(close(journey.destination_center,
            make_journey(numbered(9, 9, 3), distant, options).destination_center));
        for (double const aspect : {.5, 1., 3.}) {
            for (int step = 0; step <= 20; ++step) {
                const auto frame = evaluate(journey, step / 20., aspect);
                CHECK(std::isfinite(frame.world_origin.x));
                CHECK(std::isfinite(frame.world_origin.y));
                CHECK(std::isfinite(frame.camera_position.z));
                CHECK(frame.camera_position.z < 300);
                CHECK(length(frame.camera_target) <= (.4 * options.planet_separation) + 1e-5);
                CHECK(step / 20. > .32 || frame.travel_progress == 0);
                CHECK(step / 20. < .68 || frame.travel_progress == 1);
                for (const auto value : frame.view_projection) {
                    CHECK(std::isfinite(value));
                }
                if (step == 0 || step == 20) {
                    const auto center = step == 0 ? frame.source_center : frame.destination_center;
                    CHECK(close(center, {}));
                    CHECK(close(frame.camera_position, {0, 0, frame.radius + 2.414213562373095}));
                    CHECK(close(frame.camera_target, {}));
                }
            }
        }
    }

    void placements_survive_recreation_and_resolve_collisions() {
        using hyprimate::workspace::CompositionPlacements;
        CompositionPlacements placements;
        hyprimate::workspace::CompositionIdentities<std::shared_ptr<int>, std::weak_ptr<int>>
            lifetimes;
        auto original = std::make_shared<int>(7);
        const auto oldId = lifetimes.get(original, {});
        const auto numberedSlot = placements.get(7, {}, std::nullopt);
        original.reset();
        auto const recreated = std::make_shared<int>(7);
        const auto newId = lifetimes.get(recreated, {});
        CHECK(oldId != newId);
        CHECK(numberedSlot == 14);
        CHECK(placements.get(7, {}, std::nullopt) == numberedSlot);
        CHECK(CompositionPlacements{}.get(7, {}, std::nullopt) == numberedSlot);
        SceneOptions options;
        options.planet_layout = Layout::SolarSystem;
        auto before = numbered(oldId, 7, 0);
        before.placement = numberedSlot;
        auto after = numbered(newId, 7, 100);
        after.placement = placements.get(7, {}, std::nullopt);
        CHECK(close(layout_position(before, options), layout_position(after, options)));
        CHECK(before.identity != after.identity);
        const hyprimate::workspace::TurnComposition<int> composition{.identity = newId,
            .workspace = 7,
            .numbered = 7,
            .special = false,
            .logical_order = 100,
            .placement = numberedSlot};
        CHECK(composition.endpoint().identity == newId);
        CHECK(composition.endpoint().placement == numberedSlot);

        const auto namedSlot = placements.get(std::nullopt, "name:dev", std::nullopt);
        const auto specialSlot = placements.get(7, "7", std::string_view{"special:scratch"});
        const auto otherPair = placements.get(8, "8", std::string_view{"special:scratch"});
        CHECK(namedSlot % 2 == 1 && specialSlot % 2 == 1);
        CHECK(namedSlot != specialSlot && specialSlot != otherPair);
        CHECK(placements.get(std::nullopt, "dev", std::nullopt) == namedSlot);
        CHECK(placements.get(7, "7", std::string_view{"scratch"}) == specialSlot);
        CHECK(placements.get(std::nullopt, "dev", std::string_view{}) != namedSlot);
        const JourneyEndpoint namedBefore{.identity = 10,
            .numbered = {},
            .special = false,
            .logical_order = 0,
            .placement = namedSlot};
        auto named_after = namedBefore;
        named_after.identity = 999;
        named_after.placement = placements.get(std::nullopt, "name:dev", std::nullopt);
        CHECK(close(layout_position(namedBefore, options), layout_position(named_after, options)));
        const JourneyEndpoint specialBefore{.identity = 11,
            .numbered = 7,
            .special = true,
            .logical_order = 0,
            .placement = specialSlot};
        auto special_after = specialBefore;
        special_after.identity = 1000;
        special_after.placement = placements.get(7, "7", std::string_view{"special:scratch"});
        CHECK(close(
            layout_position(specialBefore, options), layout_position(special_after, options)));
        CHECK(
            !close(layout_position(namedBefore, options), layout_position(specialBefore, options)));
        CHECK(!close(layout_position(before, options), layout_position(specialBefore, options)));

        CompositionPlacements collisions;
        std::array<std::uint64_t, 128> slots{};
        bool resolved_beyond_initial_range = false;
        for (std::size_t index = 0; index < slots.size(); ++index) {
            const auto name = "name:collision-" + std::to_string(index);
            slots[index] = collisions.get(std::nullopt, name, std::nullopt);
            CHECK(slots[index] % 2 == 1);
            CHECK(slots[index] < (2 * (64 + slots.size())) + 1);
            resolved_beyond_initial_range = resolved_beyond_initial_range || slots[index] >= 129;
            for (std::size_t previous = 0; previous < index; ++previous) {
                CHECK(slots[index] != slots[previous]);
            }
        }
        // 128 names starting in 64 cells necessarily exercise collision resolution.
        CHECK(resolved_beyond_initial_range);
        for (std::size_t index = 0; index < slots.size(); ++index) {
            const auto name = "collision-" + std::to_string(index);
            CHECK(collisions.get(std::nullopt, name, std::nullopt) == slots[index]);
        }
    }
}  // namespace planet_scene_layout_tests

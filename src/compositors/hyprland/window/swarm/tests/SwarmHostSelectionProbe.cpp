#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include "compositors/hyprland/window/shared/PackageWindowStyle.hpp"
#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "compositors/hyprland/window/swarm/tests/SwarmHostSelectionProbe.hpp"

namespace hyprimate::shader::test {
    namespace {
        bool fail(std::string &error, std::string message) {
            error = std::move(message);
            return false;
        }

        bool verify_swarm_request_defaults(std::string &error) {
            hyprimate::config::SSwarmSettings settings;
            settings.open.duration = 321;
            settings.close.duration = 123;
            std::array<SPackageWindowRequest, 4> requests{};
            requests[1].path = "other-package";
            requests[1].parameters = R"({"other_parameter": 1})";
            requests[2].path = "disabled-move";
            requests[2].parameters = R"({"disabled_parameter": 1})";
            apply_swarm_package_defaults(settings, requests);
            if (requests[0].path != "bundled:wasm-swarm" || requests[0].duration != 321 ||
                requests[1].path != "bundled:wasm-swarm" || requests[1].duration != 123 ||
                !requests[1].parameters.empty() || requests[2].path != "bundled:wasm-swarm" ||
                requests[2].duration != -1 || !requests[2].parameters.empty() ||
                requests[2].translated_resize_move || !requests[3].path.empty())
                return fail(
                    error, "Swarm defaults did not replace only inactive Open/Close/Move requests");
            const auto configured_move = requests[2];

            requests = {};
            requests[0].path = "other-package";
            requests[0].duration = 5;
            requests[2].path = "other-package";
            requests[2].parameters = R"({"explicit_move_parameter": 2})";
            requests[2].duration = -1;
            const auto explicit_open = requests[0];
            const auto invalid_move = requests[2];
            apply_swarm_package_defaults(settings, requests);
            const auto invalid_alternate =
                std::exchange(requests[2].translated_resize_move, std::nullopt);
            if (requests[0] != explicit_open || requests[2] != invalid_move)
                return fail(
                    error, "Swarm defaults displaced an active or invalid explicit request");
            if (!invalid_alternate || invalid_alternate->path != configured_move.path)
                return fail(error, "invalid explicit Move displaced configured translated Resize");

            requests[2].duration = 15;
            requests[3].path = "disabled-resize";
            const auto explicit_move = requests[2];
            const auto disabled_resize = requests[3];
            apply_swarm_package_defaults(settings, requests);
            const auto alternate = std::exchange(requests[2].translated_resize_move, std::nullopt);
            if (requests[2] != explicit_move || requests[3] != disabled_resize || !alternate ||
                alternate->path != configured_move.path ||
                alternate->asset_key != configured_move.asset_key ||
                alternate->asset_hook != configured_move.asset_hook ||
                alternate->mapped != configured_move.mapped)
                return fail(error,
                    "explicit Move and disabled Resize did not keep a separate configured Move");

            for (const double duration : {-1.0, 25.0}) {
                requests[2].translated_resize_move = alternate;
                requests[3].duration = duration;
                const auto claimed_resize = requests[3];
                apply_swarm_package_defaults(settings, requests);
                if (requests[2] != explicit_move || requests[3] != claimed_resize)
                    return fail(
                        error, "claimed Resize did not remove the separate configured Move");
            }
            return true;
        }

        bool verify_live_parameter_refresh(std::string &error) {
            Package layout;
            // Atlas parameters can move into old live slots; preserve their captured values.
            // The manifest caches exactly the mutable slots; atlas (sprite_*) slots captured at
            // preparation are never refreshed live.
            layout.parameters = {{.name = "sprite_core_share", .initial = {}},
                {.name = "wander", .initial = {}},
                {.name = "sprite_frame_0_core", .initial = {}},
                {.name = "body_count", .initial = {}},
                {.name = "stagger", .initial = {}}};
            layout.live_parameter_mask =
                (std::uint64_t{1} << 1) | (std::uint64_t{1} << 3) | (std::uint64_t{1} << 4);
            const auto mask = layout.live_parameter_mask;
            const auto value = [](int n) { return Value{.type = ValueType::Int, .integer = n}; };
            const Values source{value(10), value(20), value(30), value(40), value(50)};
            Values target(layout.parameters.size(), value(0));
            SPackageWindowBackend::refresh_selection_values(target, source, mask);
            if (target != Values{value(0), value(20), value(0), value(40), value(50)})
                return fail(
                    error, "reordered Swarm schema did not refresh only declared live values");

            // Missing names contribute no slots; either bank can end before a selected slot.
            layout.parameters = {{.name = "standing_present", .initial = {}},
                {.name = "sprite_core_share", .initial = {}},
                {.name = "speed", .initial = {}}};
            layout.live_parameter_mask = (std::uint64_t{1} << 0) | (std::uint64_t{1} << 2);
            const auto short_mask = layout.live_parameter_mask;
            Values short_target{value(1), value(2)};
            SPackageWindowBackend::refresh_selection_values(short_target, source, short_mask);
            if (short_target != Values{value(10), value(2)})
                return fail(error, "short Swarm target did not refresh its available live value");
            target.assign(layout.parameters.size(), value(0));
            SPackageWindowBackend::refresh_selection_values(target, Values{value(7)}, short_mask);
            if (target != Values{value(7), value(0), value(0)})
                return fail(error, "short Swarm source did not leave unavailable values unchanged");
            return true;
        }
    }  // namespace

    bool verify_swarm_host_selection_cache(
        const Package &package, const Values &values, std::string &error) {
        error.clear();
        if (!verify_swarm_request_defaults(error) || !verify_live_parameter_refresh(error))
            return false;

        std::string detail;
        const auto prepare = [&](const Package &source, const Values &bank) {
            return prepare_window_selection_from_package(Event::Open, source, bank, detail);
        };
        auto base = prepare(package, values);
        if (!base.program) return fail(error, "Swarm preparation failed: " + detail);
        Package identical = package;
        auto identical_reuse = prepare(identical, values);
        if (!identical_reuse.program || identical_reuse.program != base.program)
            return fail(error, "identical Swarm manifest did not reuse its eligible generation");

        const auto count =
            std::ranges::find(package.parameters, std::string_view{"count"}, &Parameter::name);
        if (count == package.parameters.end() || count->initial.type != ValueType::Int)
            return fail(error, "Swarm package is missing its integer count parameter");
        const auto count_index = static_cast<std::size_t>(count - package.parameters.begin());
        if (count_index >= values.size() || values[count_index].type != ValueType::Int)
            return fail(error, "Swarm count value has the wrong type");
        auto changed_controls = values;
        const auto current_count = static_cast<std::int64_t>(changed_controls[count_index].integer);
        auto changed_count = current_count + 1;
        if (changed_count > count->maximum) changed_count = current_count - 1;
        if (changed_count < count->minimum || changed_count > count->maximum ||
            changed_count < std::numeric_limits<int>::min() ||
            changed_count > std::numeric_limits<int>::max())
            return fail(error, "Swarm count range has no alternate valid selection value");
        changed_controls[count_index].integer = static_cast<int>(changed_count);
        auto controls_reuse = prepare(package, changed_controls);
        if (!controls_reuse.program || controls_reuse.program != base.program ||
            controls_reuse.values != changed_controls)
            return fail(
                error, "Swarm generation did not reuse across independent event value banks");

        Package changed_mask = package;
        changed_mask.live_parameter_mask ^= std::uint64_t{1} << count_index;
        auto mask_generation = prepare(changed_mask, values);
        if (!mask_generation.program || mask_generation.program == base.program)
            return fail(error,
                "changed declared live parameter mask reused a stale Swarm generation: " + detail);

        Package changed_timing = package;
        changed_timing.window_timing = package.window_timing == WindowTiming::Natural
                                           ? WindowTiming::Fixed
                                           : WindowTiming::Natural;
        auto timing_generation = prepare(changed_timing, values);
        if (!timing_generation.program || timing_generation.program == base.program)
            return fail(
                error, "changed window timing identity reused a stale Swarm generation: " + detail);

        Package changed_image = package;
        const auto image = std::ranges::find_if(changed_image.textures, [](const Texture &texture) {
            return texture.format == Format::RGBA8 && !texture.image.empty() &&
                   !texture.image_depth;
        });
        if (image == changed_image.textures.end())
            return fail(error, "Swarm package is missing its RGBA8 atlas image");
        image->image[0] ^= 1U;
        auto image_generation = prepare(changed_image, values);
        if (!image_generation.program || image_generation.program == base.program)
            return fail(
                error, "changed RGBA image bytes reused a stale Swarm generation: " + detail);

        Package changed_dimensions = package;
        const auto dimension_image =
            std::ranges::find_if(changed_dimensions.textures, [](const Texture &texture) {
                return texture.format == Format::RGBA8 && !texture.image.empty() &&
                       !texture.image_depth;
            });
        if (dimension_image == changed_dimensions.textures.end())
            return fail(error, "Swarm package is missing its RGBA8 atlas dimensions");
        const std::uint64_t pixels = dimension_image->image.size() / 4;
        bool dimensions_changed = false;
        for (unsigned width = 1; width <= 4096; ++width) {
            if (pixels % width) continue;
            const auto height = pixels / width;
            if (height <= 4096 && (width != dimension_image->image_width ||
                                      height != dimension_image->image_height)) {
                dimension_image->image_width = width;
                dimension_image->image_height = static_cast<unsigned>(height);
                dimensions_changed = true;
                break;
            }
        }
        if (!dimensions_changed)
            return fail(
                error, "Swarm RGBA image has no distinct valid dimensions for cache isolation");
        auto dimension_generation = prepare(changed_dimensions, values);
        if (!dimension_generation.program || dimension_generation.program == base.program)
            return fail(
                error, "changed RGBA image dimensions reused a stale Swarm generation: " + detail);

        Package changed_defaults = package;
        auto &count_default = changed_defaults.parameters[count_index];
        const auto current_default = static_cast<std::int64_t>(count_default.initial.integer);
        auto next_default = current_default + 1;
        if (next_default > count_default.maximum) next_default = current_default - 1;
        if (next_default < count_default.minimum || next_default > count_default.maximum ||
            next_default < std::numeric_limits<int>::min() ||
            next_default > std::numeric_limits<int>::max())
            return fail(error, "Swarm count default has no alternate valid metadata value");
        count_default.initial.integer = static_cast<int>(next_default);
        auto default_values = parameter_values(changed_defaults);
        if (!default_values)
            return fail(error, "changed metadata defaults are invalid: " + default_values.error());
        auto default_generation = prepare(changed_defaults, *default_values);
        if (!default_generation.program || default_generation.program == base.program)
            return fail(
                error, "changed metadata defaults reused a stale Swarm generation: " + detail);

        auto identical_after = prepare(identical, values);
        if (!identical_after.program || identical_after.program != base.program)
            return fail(error, "interleaved changed generations changed Swarm cache identity");

        SPackageWindowBackend::ResourceData resources;
        std::string adapter_error;
        if (!SPackageWindowBackend::prepare_package_selection(
                resources, Event::Move, package, values, -1.0F, adapter_error))
            return fail(error, "natural Swarm Move selection failed: " + adapter_error);
        const auto &move = resources.prepared[2];
        if (!move.program ||
            std::bit_cast<std::uint32_t>(move.duration) != std::bit_cast<std::uint32_t>(-0.001F) ||
            move.program->program.package().live_parameter_mask != package.live_parameter_mask)
            return fail(
                error, "natural Swarm Move did not retain the exact -0.001 second sentinel");
        if (!SPackageWindowBackend::can_begin_motion(
                resources, hyprimate::animation::MotionKind::Move, false))
            return fail(error, "natural Move was rejected as inactive");
        if (!SPackageWindowBackend::prepare_package_selection(
                resources, Event::Open, package, values, 2.0F, adapter_error) ||
            std::bit_cast<std::uint32_t>(resources.prepared[0].duration) !=
                std::bit_cast<std::uint32_t>(2.0F * 0.001F))
            return fail(error, "positive Swarm duration did not remain fixed in seconds");
        if (!SPackageWindowBackend::prepare_package_selection(
                resources, Event::Open, package, values, 0.0F, adapter_error) ||
            resources.prepared[0].program || !resources.prepared[0].request_valid)
            return fail(error, "zero Swarm duration did not decline without a program");
        auto invalid_package = package;
        invalid_package.window_lifecycle.reset();
        if (SPackageWindowBackend::prepare_package_selection(
                resources, Event::Move, std::move(invalid_package), values, -1.0F, adapter_error) ||
            resources.prepared[2].program || !resources.prepared[2].selected ||
            resources.prepared[2].request_valid)
            return fail(error, "failed Swarm preparation reused stale selection state");

        SPackageWindowState lifecycle_state;
        lifecycle_state.renderer = std::make_unique<WindowRenderer>(base.program, 0);
        const hyprimate::Box capture{0, 0, 32, 32};
        std::string rebind_error;
        if (!lifecycle_state.renderer->resize(capture, 1, rebind_error))
            return fail(error, "Swarm renderer initialization failed: " + rebind_error);
        lifecycle_state.banks[0] = {.program = base.program,
            .values = values,
            .duration = -0.001F,
            .selected = true,
            .request_valid = true};
        lifecycle_state.route.monitor = 1;
        lifecycle_state.route.scale = 1;
        auto *retained_renderer = lifecycle_state.renderer.get();
        hyprimate::animation::Step step{};
        step.capture = {4, 6, 32, 32};
        step.monitor = 2;
        step.scale = 2;
        step.workspace = 3;
        if (!SPackageWindowBackend::rebind_window_lifecycle(lifecycle_state, step) ||
            lifecycle_state.renderer.get() != retained_renderer ||
            lifecycle_state.route.monitor != 2 || lifecycle_state.route.scale != 2 ||
            lifecycle_state.route.workspace != 3 || !lifecycle_state.rebind_pending ||
            !lifecycle_state.renderer->resize(step.capture, step.scale, rebind_error) ||
            lifecycle_state.renderer->window_pose(WindowPoseSelection::Staged) ||
            lifecycle_state.renderer->window_pose(WindowPoseSelection::Committed) ||
            lifecycle_state.renderer->capture_model_observation())
            return fail(
                error, "Swarm monitor/scale rebind did not retain and fence its active renderer");
        SPackageWindowState generic_state;
        generic_state.renderer = std::make_unique<WindowRenderer>(image_generation.program, 0);
        generic_state.banks[0] = {.program = image_generation.program,
            .values = values,
            .duration = 0.001F,
            .selected = true,
            .request_valid = true};
        generic_state.route.monitor = 1;
        generic_state.route.scale = 1;
        if (!generic_state.renderer->resize(capture, 1, rebind_error) ||
            !SPackageWindowBackend::rebind_window_lifecycle(generic_state, step) ||
            generic_state.route.monitor != 2 || generic_state.route.scale != 2 ||
            !generic_state.rebind_pending ||
            generic_state.renderer->validate_window_capture(capture, 1, rebind_error) ||
            !generic_state.renderer->validate_window_capture(step.capture, 2, rebind_error) ||
            generic_state.renderer->window_pose(WindowPoseSelection::Committed))
            return fail(
                error, "generic renderer failed to reauthorize scale or fence the old source");
        return true;
    }
}  // namespace hyprimate::shader::test

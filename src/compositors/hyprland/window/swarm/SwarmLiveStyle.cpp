#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "shader/Package.hpp"
#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmConfig.hpp"
#include "window/swarm/SwarmGeometry.hpp"

namespace {
    namespace shader = hyprimate::shader;

    shader::Value exact(double value) {
        shader::Value result;
        result.type = shader::ValueType::Vec4;
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (unsigned i = 0; i < 4; ++i)
            result.numbers[i] = static_cast<float>((bits >> (16 * i)) & 0xffff);
        return result;
    }

    bool prepare_swarm_asset(std::string_view sprite,
        shader::Package &package,
        shader::Values &values,
        std::string &error) {
        const auto texture = std::ranges::find_if(package.textures,
            [](const shader::Texture &candidate) { return candidate.name == "atlas"; });
        if (texture == package.textures.end()) {
            error = "Swarm package is missing atlas";
            return false;
        }
        hyprimate::SwarmSpriteSheet sheet;
        constexpr unsigned FRAMES = 8;
        if (!hyprimate::bake_swarm_atlas(sprite,
                HYPRIMATE_SPRITE_DIR,
                HYPRIMATE_EMBED_BUILTIN_SPRITES,
                sheet,
                texture->image) ||
            sheet.frames.size() != FRAMES) {
            error = "cannot load Swarm sprite: ";
            error += sprite;
            return false;
        }
        texture->image_width =
            (FRAMES + hyprimate::swarm_geometry::SHAPE_CELLS) * hyprimate::swarm_geometry::CELL_PX;
        texture->image_height = hyprimate::swarm_geometry::CELL_PX;
        texture->image_depth = 0;

        // The guest reconstructs the original doubles from four exact 16-bit words.
        const auto set_exact = [&](std::string_view name, double metric) {
            const auto it = std::ranges::find(package.parameters, name, &shader::Parameter::name);
            if (it == package.parameters.end() || it->initial.type != shader::ValueType::Vec4) {
                error = "Swarm package is missing parameter ";
                error += name;
                return false;
            }
            values[static_cast<std::size_t>(it - package.parameters.begin())] = exact(metric);
            return true;
        };
        if (!set_exact("sprite_core_share", sheet.core_share)) return false;
        constexpr std::array<std::string_view, 4> fields{"centre_x", "centre_y", "core", "reach"};
        constexpr std::string_view prefix = "sprite_frame_0_";
        std::string name{prefix};
        name.reserve(prefix.size() + fields.front().size());
        for (std::size_t i = 0; i < sheet.frames.size(); ++i) {
            name[prefix.size() - 2] = static_cast<char>('0' + i);
            const auto &frame = sheet.frames[i];
            const std::array components{frame.centre.x, frame.centre.y, frame.core, frame.reach};
            for (std::size_t j = 0; j < fields.size(); ++j) {
                name.resize(prefix.size());
                name += fields[j];
                if (!set_exact(name, components[j])) return false;
            }
        }
        return true;
    }

    void apply_defaults(SPackageWindowRequest &request, const auto &settings, double duration) {
        if (!request.path.empty() && request.duration != 0) return;

        // Parameters of a disabled explicit package do not apply to its fallback.
        if (!request.path.empty()) request.parameters.clear();
        request.path = "bundled:wasm-swarm";
        request.duration = duration;
        request.configured_style = true;
        request.asset_key = settings.sprite;
        request.asset_hook = prepare_swarm_asset;

        using hyprimate::backend::int_value;
        using hyprimate::backend::real_value;
        constexpr bool HAS_SIDES = requires { settings.loneWindowSides; };
        request.mapped.reserve(HAS_SIDES ? 10 : 9);
        request.mapped = {{"count", int_value(settings.count)},
            {"speed", real_value(settings.speed)},
            {"stagger", real_value(settings.stagger)},
            {"cohesion", real_value(settings.cohesion)},
            {"separation", real_value(settings.separation)},
            {"responsiveness", real_value(settings.agility)},
            {"settling", real_value(settings.settling)},
            {"wander", real_value(settings.wander)},
            {"variation", real_value(settings.variation)}};
        if constexpr (HAS_SIDES) {
            const auto sides = swarm_sides(settings.loneWindowSides);
            int bits = 0;
            using hyprimate::Edge;
            if (sides.has(Edge::Top)) bits |= 1;
            if (sides.has(Edge::Bottom)) bits |= 2;
            if (sides.has(Edge::Left)) bits |= 4;
            if (sides.has(Edge::Right)) bits |= 8;
            request.mapped.emplace_back("lone_window_sides", int_value(bits));
        }
    }
}  // namespace

void apply_swarm_package_defaults(const hyprimate::config::SSwarmSettings &settings,
    std::array<SPackageWindowRequest, 4> &requests) {
    apply_defaults(requests[0], settings.open, settings.open.duration);
    apply_defaults(requests[1], settings.close, settings.close.duration);
    // Movement has no fixed duration; the guest controls natural settling.
    apply_defaults(requests[2], settings.movement, -1.0);
}

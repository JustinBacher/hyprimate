#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "shader/Package.hpp"
#include "window/swarm/SwarmAtlas.hpp"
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
        constexpr unsigned framesValue = 8;
        if (!hyprimate::bake_swarm_atlas(sprite,
                HYPRIMATE_SPRITE_DIR,
                HYPRIMATE_EMBED_BUILTIN_SPRITES,
                sheet,
                texture->image) ||
            sheet.frames.size() != framesValue) {
            error = "cannot load Swarm sprite: ";
            error += sprite;
            return false;
        }
        texture->image_width = (framesValue + hyprimate::swarm_geometry::SHAPE_CELLS) *
                               hyprimate::swarm_geometry::CELL_PX;
        texture->image_height = hyprimate::swarm_geometry::CELL_PX;
        texture->image_depth = 0;

        // The guest reconstructs the original doubles from four exact 16-bit words.
        const auto setExact = [&](std::string_view name, double metric) {
            const auto it = std::ranges::find(package.parameters, name, &shader::Parameter::name);
            if (it == package.parameters.end() || it->initial.type != shader::ValueType::Vec4) {
                error = "Swarm package is missing parameter ";
                error += name;
                return false;
            }
            values[static_cast<std::size_t>(it - package.parameters.begin())] = exact(metric);
            return true;
        };
        if (!setExact("sprite_core_share", sheet.core_share)) return false;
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
                if (!setExact(name, components[j])) return false;
            }
        }
        return true;
    }

}  // namespace

hyprimate::shader::WindowAssetHook sprite_asset_hook() noexcept {
    return prepare_swarm_asset;
}

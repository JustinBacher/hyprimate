#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "shader/Package.hpp"
#include "shader/PackageSelection.hpp"
#include "window/swarm/SwarmAtlas.hpp"
#include "window/swarm/SwarmConfig.hpp"
#include "window/swarm/SwarmGeometry.hpp"

namespace {
    namespace shader = hyprimate::shader;

    struct Atlas {
        hyprimate::SwarmSpriteSheet sheet;
        std::vector<std::uint8_t> pixels;
        cairo_status_t status = CAIRO_STATUS_SUCCESS;
    };

    bool parameter(const shader::Package &package, shader::Values &values,
        std::string_view name, shader::Value value, std::string &error) {
        const auto it = std::ranges::find(package.parameters, name, &shader::Parameter::name);
        if (it == package.parameters.end() || it->initial.type != value.type) {
            error = "Swarm package is missing parameter " + std::string(name);
            return false;
        }
        values[static_cast<std::size_t>(it - package.parameters.begin())] = value;
        return true;
    }

    shader::Value real(double value) {
        shader::Value result;
        result.type = shader::ValueType::Float;
        result.numbers[0] = static_cast<float>(value);
        return result;
    }

    shader::Value integer(int value) {
        shader::Value result;
        result.type = shader::ValueType::Int;
        result.integer = value;
        return result;
    }

    shader::Value exact(double value) {
        shader::Value result;
        result.type = shader::ValueType::Vec4;
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (unsigned i = 0; i < 4; ++i)
            result.numbers[i] = static_cast<float>((bits >> (16 * i)) & 0xffff);
        return result;
    }

    template <class Settings>
    bool prepare(SPackageWindowBackend::ResourceData &resources, shader::Event event,
        const Settings &settings, double duration, std::map<std::string, Atlas> &atlases,
        std::string &error) {
        auto &atlas = atlases[settings.sprite];
        if (atlas.pixels.empty() && atlas.status == CAIRO_STATUS_SUCCESS)
            atlas.status = hyprimate::bake_swarm_atlas(settings.sprite, HYPRIMATE_SPRITE_DIR,
                HYPRIMATE_EMBED_BUILTIN_SPRITES, atlas.sheet, atlas.pixels);
        if (atlas.status != CAIRO_STATUS_SUCCESS || atlas.sheet.frames.size() != 8) {
            error = "cannot load Swarm sprite: " + settings.sprite;
            return false;
        }
        auto path = shader::resolve_package_selection("bundled:wasm-swarm");
        if (!path) { error = path.error(); return false; }
        auto package = shader::load_package(*path);
        if (!package) { error = package.error(); return false; }
        auto values = shader::parameter_values(*package);
        if (!values) { error = values.error(); return false; }
        const auto texture = std::ranges::find_if(package->textures,
            [](const shader::Texture &candidate) { return candidate.name == "atlas"; });
        if (texture == package->textures.end()) {
            error = "Swarm package is missing atlas";
            return false;
        }
        constexpr unsigned width = (8 + hyprimate::swarm_geometry::SHAPE_CELLS) * hyprimate::swarm_geometry::CELL_PX;
        constexpr unsigned height = hyprimate::swarm_geometry::CELL_PX;
        texture->image_width = width;
        texture->image_height = height;
        texture->image_depth = 0;
        texture->image.resize(atlas.pixels.size());
        for (std::size_t i = 0; i < atlas.pixels.size(); i += 4) {
            std::uint32_t argb;
            std::memcpy(&argb, atlas.pixels.data() + i, sizeof(argb));
            texture->image[i] = static_cast<std::uint8_t>(argb >> 16);
            texture->image[i + 1] = static_cast<std::uint8_t>(argb >> 8);
            texture->image[i + 2] = static_cast<std::uint8_t>(argb);
            texture->image[i + 3] = static_cast<std::uint8_t>(argb >> 24);
        }
        const auto set = [&](std::string_view name, shader::Value value) {
            return parameter(*package, *values, name, value, error);
        };
        if (!set("count", integer(settings.count)) || !set("speed", real(settings.speed)) ||
            !set("stagger", real(settings.stagger)) || !set("cohesion", real(settings.cohesion)) ||
            !set("separation", real(settings.separation)) || !set("responsiveness", real(settings.agility)) ||
            !set("settling", real(settings.settling)) || !set("wander", real(settings.wander)) ||
            !set("variation", real(settings.variation)) ||
            !set("sprite_core_share", exact(atlas.sheet.core_share))) return false;
        if constexpr (requires { settings.loneWindowSides; }) {
            const auto sides = swarm_sides(settings.loneWindowSides);
            int bits = 0;
            using hyprimate::Edge;
            if (sides.has(Edge::Top)) bits |= 1;
            if (sides.has(Edge::Bottom)) bits |= 2;
            if (sides.has(Edge::Left)) bits |= 4;
            if (sides.has(Edge::Right)) bits |= 8;
            if (!set("lone_window_sides", integer(bits))) return false;
        }
        constexpr std::array fields{"centre_x", "centre_y", "core", "reach"};
        for (std::size_t i = 0; i < atlas.sheet.frames.size(); ++i) {
            const auto &frame = atlas.sheet.frames[i];
            const std::array components{frame.centre.x, frame.centre.y, frame.core, frame.reach};
            for (std::size_t j = 0; j < fields.size(); ++j)
                if (!set("sprite_frame_" + std::to_string(i) + "_" + fields[j], exact(components[j])))
                    return false;
        }
        const auto live_parameters = SSwarmModule::live_parameter_mask(*package);
        return SPackageWindowBackend::prepare_package_selection(resources,
            event,
            std::move(*package),
            std::move(*values),
            static_cast<float>(duration),
            shader::WindowProgramOrigin::TrustedSwarm,
            error,
            live_parameters);
    }
}

std::array<std::string, SSwarmModule::EVENT_COUNT> SSwarmModule::refresh(Resources &resources,
    const hyprimate::config::SSwarmSettings &settings, bool force) {
    std::array<std::string, EVENT_COUNT> errors;
    if (!force && resources.swarm_settings && *resources.swarm_settings == settings) return errors;
    std::map<std::string, Atlas> atlases;
    const auto update = [&](std::size_t index, shader::Event event, const auto &options, double duration) {
        if (duration == 0) {
            resources.prepared[index] = {.selected = true};
        } else if (!prepare(resources, event, options, duration, atlases, errors[index])) {
            resources.prepared[index] = {.selected = true, .request_valid = false};
        }
    };
    update(0, shader::Event::Open, settings.open, settings.open.duration);
    update(1, shader::Event::Close, settings.close, settings.close.duration);
    // Movement has no fixed duration; the guest controls natural settling.
    update(2, shader::Event::Move, settings.movement, -1.0);
    resources.prepared[3] = {};
    resources.update(resources.prepared, SPackageWindowBackend::prepare_settings);
    resources.swarm_settings = settings;
    return errors;
}

std::uint64_t SSwarmModule::live_parameter_mask(const shader::Package &package) noexcept {
    using namespace std::string_view_literals;
    constexpr std::array names{
        "body_count"sv,
        "cohesion"sv,
        "content_count"sv,
        "corner_radius"sv,
        "count"sv,
        "creature_count"sv,
        "cut_count"sv,
        "layer_data"sv,
        "lone_window_sides"sv,
        "mask_count"sv,
        "output_inverse_size"sv,
        "piece_count"sv,
        "responsiveness"sv,
        "separation"sv,
        "settling"sv,
        "smoothing_present"sv,
        "speed"sv,
        "stagger"sv,
        "standing_present"sv,
        "variation"sv,
        "wander"sv,
    };
    static_assert(shader::MAX_PARAMETERS <= 64);
    std::uint64_t mask = 0;
    const auto limit = std::min<std::size_t>(package.parameters.size(), shader::MAX_PARAMETERS);
    for (std::size_t i = 0; i < limit; ++i)
        if (std::ranges::find(names, package.parameters[i].name) != names.end())
            mask |= std::uint64_t{1} << i;
    return mask;
}

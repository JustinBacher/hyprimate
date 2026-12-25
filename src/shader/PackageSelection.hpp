#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace hyprimate::shader {
    // Non-bundled selections pass through unchanged. The root overload permits
    // testing the exact production resolution rules without installing files.
    std::expected<std::string, std::string> resolve_package_selection(
        std::string_view selection, const std::filesystem::path &bundled_root);
    std::expected<std::string, std::string> resolve_package_selection(std::string_view selection);

    // The option descriptor beside an effect's manifests; never itself a manifest.
    inline constexpr std::string_view EFFECT_CONFIG_FILE = "config.json";

    // Directories searched for an effect ID, each holding one directory per effect.
    // An empty path is not searched.
    struct EffectRoots {
        std::filesystem::path shipped, user;
    };
    struct EffectLocation {
        // The ID, or the package directory for an effect selected by path.
        std::string id;
        std::filesystem::path directory;
        // Set only when the selection names one manifest file.
        std::string manifest;
        bool operator==(const EffectLocation &) const = default;
    };
    // The compiled-in install directory and the XDG data directory of this user.
    EffectRoots effect_roots();
    // A selection starting with / or ~/ is a package directory or manifest file;
    // anything else is an effect ID.
    std::expected<EffectLocation, std::string> resolve_effect(
        std::string_view selection, const EffectRoots &roots);
}  // namespace hyprimate::shader

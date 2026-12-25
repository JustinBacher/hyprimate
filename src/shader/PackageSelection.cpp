#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "shader/PackageJson.hpp"
#include "shader/PackageSelection.hpp"

namespace hyprimate::shader {
    namespace {
        bool valid_component(std::string_view name) {
            return !name.empty() && std::ranges::all_of(name, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
            });
        }

        bool valid_effect_id(std::string_view name) {
            return !name.empty() && std::ranges::all_of(name, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
            });
        }

        bool beneath(const std::filesystem::path &path, const std::filesystem::path &root) {
            auto parent = root.begin();
            auto child = path.begin();
            for (; parent != root.end(); ++parent, ++child) {
                if (child == path.end() || *child != *parent) return false;
            }
            return child != path.end();
        }
        // Packages that install as part of one effect directory, by their selector name.
        // Keep in step with hyprimate_installed_package_dir() in tools/WasmPackages.cmake.
        constexpr std::array<std::pair<std::string_view, std::string_view>, 8> INSTALLED_AS{
            {{"burn-v2", "burn/v2"},
                {"cloth-gpu", "cloth/move"},
                {"cloth-resize", "cloth/resize"},
                {"cloth-transition", "cloth/transition"},
                {"paper-crumple", "paper/crumple"},
                {"paper-resize", "paper/resize"},
                {"paper-worker", "paper/move"},
                {"planet-hop", "planet_hop"}}};
        std::string_view installed_directory(std::string_view package) {
            const auto *found = std::ranges::find(
                INSTALLED_AS, package, &std::pair<std::string_view, std::string_view>::first);
            return found == INSTALLED_AS.end() ? package : found->second;
        }
    }  // namespace

    std::expected<std::string, std::string> resolve_package_selection(
        std::string_view selection, const std::filesystem::path &bundled_root) {
        constexpr std::string_view prefix = "bundled:";
        if (!selection.starts_with(prefix)) return std::string(selection);
        const auto name = selection.substr(prefix.size());
        const auto slash = name.find('/');
        const auto package = name.substr(0, slash);
        const auto variant =
            slash == std::string_view::npos ? std::string_view{} : name.substr(slash + 1);
        if (!valid_component(package) ||
            (slash != std::string_view::npos && !valid_component(variant)))
            return std::unexpected("invalid bundled shader selector: " + std::string(selection));

        std::error_code error;
        const auto root = std::filesystem::canonical(bundled_root, error);
        if (error)
            return std::unexpected(
                "bundled shader directory unavailable: " + bundled_root.string());
        const auto filename = variant.empty() ? "effect.json" : std::string(variant) + ".json";
        const auto manifest =
            std::filesystem::canonical(root / installed_directory(package) / filename, error);
        if (error || !beneath(manifest, root))
            return std::unexpected(
                "bundled shader not found or outside its directory: " + std::string(selection));
        if (!std::filesystem::is_regular_file(manifest, error) || error)
            return std::unexpected(
                "bundled shader is not a regular file: " + std::string(selection));
        return manifest.string();
    }

    std::expected<std::string, std::string> resolve_package_selection(std::string_view selection) {
        return resolve_package_selection(selection, HYPRIMATE_BUNDLED_SHADER_DIR);
    }

    EffectRoots effect_roots() {
        constexpr auto directory = "hyprimate/shaders";
        EffectRoots roots{.shipped = HYPRIMATE_BUNDLED_SHADER_DIR, .user = {}};
        // The XDG specification ignores relative values.
        if (const char *data = std::getenv("XDG_DATA_HOME"); data && *data == '/')
            roots.user = std::filesystem::path(data) / directory;
        else if (const char *home = std::getenv("HOME"); home && *home == '/')
            roots.user = std::filesystem::path(home) / ".local/share" / directory;
        return roots;
    }

    std::expected<EffectLocation, std::string> resolve_effect(
        std::string_view selection, const EffectRoots &roots) {
        namespace fs = std::filesystem;
        const auto name = "effect \"" + std::string(selection) + '"';
        std::error_code error;
        if (selection.starts_with('/') || selection.starts_with("~/")) {
            fs::path path;
            try {
                path = fs::canonical(package_detail::expand(std::string(selection)), error);
            } catch (const std::runtime_error &failure) {
                return std::unexpected(name + ": " + failure.what());
            }
            if (error) return std::unexpected(name + ": " + error.message());
            if (fs::is_directory(path, error)) return EffectLocation{path.string(), path, {}};
            if (!fs::is_regular_file(path, error))
                return std::unexpected(name + " is not a directory or a manifest file");
            if (path.filename() == EFFECT_CONFIG_FILE)
                return std::unexpected(name + ": select the directory that contains " +
                                       std::string(EFFECT_CONFIG_FILE) + " instead");
            return EffectLocation{path.parent_path().string(), path.parent_path(), path.filename()};
        }
        if (!valid_effect_id(selection))
            return std::unexpected(name +
                                   " is not a valid name; use lowercase letters, digits, - and _, "
                                   "or a path that starts with / or ~/");

        fs::path shipped, user;
        if (const auto root = fs::canonical(roots.shipped, error); !error) {
            const auto candidate = fs::canonical(root / selection, error);
            if (!error && beneath(candidate, root) && fs::is_directory(candidate, error))
                shipped = candidate;
        }
        // Users may link an effect into their own directory from a checkout.
        if (!roots.user.empty())
            if (const auto candidate = fs::canonical(roots.user / selection, error);
                !error && fs::is_directory(candidate, error))
                user = candidate;

        if (!shipped.empty() && !user.empty() && shipped != user)
            return std::unexpected(name + " exists in both " + shipped.string() + " and " +
                                   user.string() + "; rename one or select it by path");
        if (shipped.empty() && user.empty())
            return std::unexpected(
                name + " not found in " + roots.shipped.string() +
                (roots.user.empty() ? std::string{} : " or " + roots.user.string()));
        return EffectLocation{
            std::string(selection), shipped.empty() ? std::move(user) : std::move(shipped), {}};
    }
}  // namespace hyprimate::shader

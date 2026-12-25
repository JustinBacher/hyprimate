#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <unistd.h>

#include "shader/BackendSelection.hpp"
#include "shader/EffectCatalog.hpp"
#include "shader/Package.hpp"
#include "shader/PackageSelection.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"

namespace fs = std::filesystem;
using namespace hyprimate::shader;

namespace {
    void check(bool condition, const char *message) {
        if (!condition) throw std::runtime_error(message);
    }

    struct Fixture {
        fs::path directory;
        Fixture() {
            auto pattern = (fs::temp_directory_path() / "hyprimate-selection-XXXXXX").string();
            const char *result = mkdtemp(pattern.data());
            check(result != nullptr, "mkdtemp");
            directory = result;
        }
        ~Fixture() {
            std::error_code error;
            fs::remove_all(directory, error);
        }
    };

    void selectors() {
        const Fixture fixture;
        const auto root = fixture.directory / "root";
        fs::create_directories(root / "sample");
        std::ofstream(root / "sample" / "effect.json") << "{}";
        std::ofstream(root / "sample" / "alternate.json") << "{}";
        std::ofstream(fixture.directory / "outside.json") << "{}";
        auto plain = resolve_package_selection("~/my/effect.json", root);
        check(plain && *plain == "~/my/effect.json", "ordinary paths pass through");
        auto unqualified = resolve_package_selection("sample", root);
        check(unqualified && *unqualified == "sample",
            "unqualified paths do not select bundled packages");
        auto standard = resolve_package_selection("bundled:sample", root);
        check(standard && fs::path(*standard) == fs::canonical(root / "sample" / "effect.json"),
            "default manifest");
        auto variant = resolve_package_selection("bundled:sample/alternate", root);
        check(variant && fs::path(*variant) == fs::canonical(root / "sample" / "alternate.json"),
            "variant manifest");
        for (const auto *invalid : {"bundled:",
                 "bundled:../outside",
                 "bundled:/sample",
                 "bundled:sample/",
                 "bundled:sample/../outside",
                 "bundled:sample/effect.json",
                 "bundled:Sample",
                 "bundled:missing"})
            check(!resolve_package_selection(invalid, root), "reject invalid or missing selector");
        fs::create_symlink(fixture.directory / "outside.json", root / "sample" / "escape.json");
        check(!resolve_package_selection("bundled:sample/escape", root),
            "reject manifest symlink escape");
        fs::create_directory_symlink(fixture.directory, root / "escape");
        check(!resolve_package_selection("bundled:escape/outside", root),
            "reject package symlink escape");
        check(!resolve_package_selection("bundled:sample", fixture.directory / "missing"),
            "missing root fails");
    }

    void installed(const fs::path &root) {
        for (const auto *name : {"compute-particles",
                 "compute-stencil",
                 "cube",
                 "depth",
                 "diffusion",
                 "environment-emitter",
                 "fade",
                 "lava",
                 "motion",
                 "particles",
                 "planet_hop",
                 "private-blend",
                 "reactive-burn",
                 "reactive-water",
                 "refraction",
                 "rotation",
                 "wallpaper",
                 "swarm",
                 "workspace",
                 "workspace-stack"})
            check(fs::is_directory(root / name), "installed package missing");

        // Also load every installed package and its named manifests.
        for (const auto &package_dir : fs::directory_iterator(root)) {
            if (!package_dir.is_directory()) continue;
            const auto &dir = package_dir.path();
            const auto name = dir.filename().string();
            bool found = false;
            for (const auto &entry : fs::directory_iterator(dir)) {
                if (entry.path().extension() != ".json" ||
                    entry.path().filename() == EFFECT_CONFIG_FILE)
                    continue;
                found = true;
                const auto stem = entry.path().stem().string();
                auto explicit_path = load_package(entry.path().string());
                check(bool(explicit_path), "explicit installed manifest load");
                if (name.find('_') != std::string::npos) continue;
                const std::string selector =
                    std::string("bundled:") + name + (stem == "effect" ? "" : "/" + stem);
                const auto resolved = resolve_package_selection(selector, root);
                check(bool(resolved), "installed selector resolution");
                auto selected = load_package(*resolved);
                if (!selected) throw std::runtime_error(selector + ": " + selected.error());
                selected->path.clear();
                explicit_path->path.clear();
                check(
                    *selected == *explicit_path, "selector and path have identical cache content");
            }
            check(found || fs::exists(dir / EFFECT_CONFIG_FILE),
                "installed package has no manifests");

            // The same directory loads as an effect by name, except for packages that
            // only have named manifests or only draw wallpaper.
            if (!fs::exists(dir / EFFECT_CONFIG_FILE)) {
                if (!fs::exists(dir / "effect.json")) continue;
                const auto package = load_package((dir / "effect.json").string());
                if (package && package->events == std::vector{Event::Wallpaper}) continue;
            }
            const auto location = resolve_effect(name, {.shipped = root, .user = {}});
            if (!location) throw std::runtime_error(location.error());
            const auto effect = load_effect(*location);
            if (!effect) throw std::runtime_error(effect.error());
            for (const auto event :
                {Event::Open, Event::Close, Event::Move, Event::Resize, Event::Workspace}) {
                if (!effect->supports(event)) continue;
                const auto resolved = resolve_effect_event(*effect, event, {});
                if (!resolved) throw std::runtime_error(resolved.error());
            }
        }
        for (const auto &[name, directory] : {std::pair{"burn-v2", "burn/v2"},
                 std::pair{"cloth-gpu", "cloth/move"},
                 std::pair{"cloth-resize", "cloth/resize"},
                 std::pair{"cloth-transition", "cloth/transition"},
                 std::pair{"paper-crumple", "paper/crumple"},
                 std::pair{"paper-resize", "paper/resize"},
                 std::pair{"paper-worker", "paper/move"},
                 std::pair{"planet-hop", "planet_hop"}}) {
            const auto resolved = resolve_package_selection(std::string("bundled:") + name, root);
            check(
                resolved && fs::path(*resolved) == fs::canonical(root / directory / "effect.json"),
                "an earlier package name resolves in its effect directory");
        }
        // Every window effect has the events it had as a style.
        for (const auto *name :
            {"liquid", "paper", "cloth", "burn", "construction", "smoke", "bubble"}) {
            const auto effect = load_effect({name, fs::canonical(root / name), {}});
            if (!effect) throw std::runtime_error(effect.error());
            for (const auto event : {Event::Open, Event::Close, Event::Move, Event::Resize})
                check(effect->supports(event) ==
                          !(event == Event::Resize && std::string_view(name) == "bubble"),
                    "shipped window effect events");
        }
        for (const auto &[name, event] : {std::pair{"fade", Event::Open},
                 std::pair{"rotation", Event::Workspace},
                 std::pair{"wallpaper", Event::Wallpaper}}) {
            const auto path = resolve_package_selection(std::string("bundled:") + name, root);
            check(bool(path), "event selector resolution");
            const auto package = load_package(*path);
            check(package && package->supports(event), "installed selector supports its event");
            if (event == Event::Open) {
                check(!package->supports(Event::Move), "Fade cannot be selected for Move");
                const auto tint = parameter_values(*package, R"({"tint":[0.25,0.5,0.75]})");
                check(tint && tint->size() == 1 &&
                          tint->front().numbers == std::array<float, 4>{0.25F, 0.5F, 0.75F, 0.F},
                    "bundled Fade uses the selected manifest's typed tint");
                check(!parameter_values(*package, R"({"tint":[0.25,0.5]})"),
                    "bundled Fade rejects a malformed tint rather than using its default");
            }
        }
    }

    bool same_bytes(const fs::path &left, const fs::path &right) {
        std::ifstream a(left, std::ios::binary), b(right, std::ios::binary);
        return a && b &&
               std::equal(std::istreambuf_iterator<char>(a),
                   std::istreambuf_iterator<char>(),
                   std::istreambuf_iterator<char>(b),
                   std::istreambuf_iterator<char>());
    }

    // `entry` is name=build-dir; the build dir is empty for a staged package.
    void generated_package(const fs::path &root, std::string_view entry) {
        const auto split = entry.find('=');
        check(split != std::string_view::npos, "generated package argument must be name=build-dir");
        const std::string name{entry.substr(0, split)};
        const fs::path buildDir{std::string{entry.substr(split + 1)}};
        const auto resolved = resolve_package_selection("bundled:" + name, root);
        if (!resolved) throw std::runtime_error(name + ": not installed");
        const auto installedDir = fs::path(*resolved).parent_path();
        auto package = load_package(*resolved);
        if (!package) throw std::runtime_error(name + ": " + package.error());
        if (!buildDir.empty()) {
            for (const auto &asset : fs::directory_iterator(buildDir)) {
                // Older build trees can still contain Smoke's former compile input.
                if (name == "smoke" && asset.path().filename() == "parameter_indices.hpp") {
                    check(!fs::exists(installedDir / asset.path().filename()),
                        "Smoke header must not be installed");
                    continue;
                }
                if (fs::file_size(asset.path()) == 0 ||
                    !same_bytes(asset.path(), installedDir / asset.path().filename()))
                    throw std::runtime_error(name + ": installed generated asset differs: " +
                                             asset.path().filename().string());
            }
        }

        const auto &lifecycle = package->window_lifecycle;
        if (name == "liquid") {
            check(package->supports(Event::Open) && package->supports(Event::Move) &&
                      package->supports(Event::Close),
                "installed Liquid supports Open, Move and Close");
            if (!buildDir.empty())
                check(lifecycle && lifecycle->close_placement == WindowClosePlacement::Fixed,
                    "built Liquid uses the qualified fixed Close placement");
        } else if (name == "cloth-gpu") {
            check(package->events == std::vector{Event::Move} && lifecycle &&
                      lifecycle->maps_blur() && !lifecycle->compute_schedule.empty(),
                "GPU Cloth supports mapped Move");
        } else if (name == "construction") {
            // Every manifest loads, and the unified guest serves the whole
            // lifecycle through one instance.
            check(package->supports(Event::Open),
                "installed Construction default manifest supports Open");
            for (const auto &entry : fs::directory_iterator(installedDir)) {
                if (entry.path().extension() != ".json" ||
                    entry.path().filename() == EFFECT_CONFIG_FILE)
                    continue;
                check(bool(load_package(entry.path().string())), "construction manifest loads");
            }
            const auto unifiedPath =
                resolve_package_selection("bundled:construction/effect-unified", root);
            check(bool(unifiedPath), "construction unified selector resolution");
            const auto unified = load_package(*unifiedPath);
            check(unified && unified->supports(Event::Open) && unified->supports(Event::Move) &&
                      unified->supports(Event::Resize) && unified->supports(Event::Close),
                "construction unified supports Open, Move, Resize and Close");
        } else if (name == "burn" || name == "burn-v2") {
            check(lifecycle && lifecycle->maps_blur() &&
                      lifecycle->close_blur == WindowCloseBlur::NativeUnwarped,
                "installed Burn preserves mapped and retained Close blur");
            check(std::ranges::any_of(package->continuations,
                      [](const auto &c) {
                          return !c.diagnostic_only &&
                                 c.observation_scope == ContinuationObservationScope::CurrentOutput;
                      }),
                "installed Burn uses scoped continuation for detached effects");
        } else if (name == "bubble") {
            check(package->supports(Event::Open) && package->supports(Event::Move) &&
                      package->supports(Event::Close) && !package->supports(Event::Resize),
                "installed Bubble supports Open, Move and Close, not independent Resize");
            check(lifecycle && lifecycle->maps_blur() &&
                      lifecycle->close_blur == WindowCloseBlur::Posed &&
                      lifecycle->close_placement == WindowClosePlacement::Fixed,
                "installed Bubble preserves mapped and fixed retained Close blur");
        } else if (name == "smoke") {
            check(package->supports(Event::Open) && package->supports(Event::Close) &&
                      package->supports(Event::Move) && package->supports(Event::Resize),
                "installed Smoke supports all window events");
            if (!buildDir.empty())
                check(lifecycle && lifecycle->capture_projection,
                    "built Smoke provides capture projection");
        } else if (name == "swarm") {
            check(package->supports(Event::Open) && package->supports(Event::Close) &&
                      package->supports(Event::Move) && !package->supports(Event::Resize) &&
                      !package->supports(Event::Workspace) && !package->supports(Event::Wallpaper),
                "installed Swarm supports only Open, Close and Move");
        } else {
            // Paper and Cloth sheets: one event each, transitions continue Open into Close.
            const bool transition = name == "paper-crumple" || name == "cloth-transition";
            const auto event = transition                  ? Event::Open
                               : name.ends_with("-resize") ? Event::Resize
                                                           : Event::Move;
            for (const auto candidate : {Event::Open,
                     Event::Close,
                     Event::Move,
                     Event::Resize,
                     Event::Workspace,
                     Event::Wallpaper})
                check(package->supports(candidate) ==
                          (candidate == event || (candidate == Event::Close && transition)),
                    "sheet package event capabilities");
            check(lifecycle && lifecycle->worker_version == 3 &&
                      lifecycle->presentation_checkpoints && lifecycle->handoff_bytes &&
                      lifecycle->continue_open_to_close == transition,
                "sheet package retains worker and continuation capabilities");
            if (name == "paper-crumple")
                check(lifecycle->handoff_bytes == hyprimate::paper_interaction_handoff::V3_BYTES,
                    "installed Paper retains its handoff worker contract");
        }

        // An installed package is self-contained: a copy loads identically,
        // and a copy without its fragment shaders fails instead of finding them elsewhere.
        const Fixture external;
        const auto copy = external.directory / name;
        fs::copy(installedDir, copy, fs::copy_options::recursive);
        auto copied = load_package((copy / "effect.json").string());
        if (!copied) throw std::runtime_error(name + " copy: " + copied.error());
        package->path.clear();
        copied->path.clear();
        check(*package == *copied, "copied generated package loads identically");
        if (name == "cloth-gpu") {
            fs::resize_file(copy / "topology.u32le", 16);
            check(!load_package((copy / "effect.json").string()),
                "truncated GPU topology must fail to load");
            fs::copy_file(installedDir / "topology.u32le",
                copy / "topology.u32le",
                fs::copy_options::overwrite_existing);
        }
        std::vector<fs::path> fragments;
        for (const auto &asset : fs::directory_iterator(copy))
            if (asset.path().extension() == ".frag") fragments.push_back(asset.path());
        check(!fragments.empty(), "generated package has fragment shaders");
        for (const auto &fragment : fragments) fs::remove(fragment);
        check(!load_package((copy / "effect.json").string()),
            "copy without its shaders must fail to load");
    }

    // Every case whose backend defaults to a bundled package must resolve in
    // an ordinary install.
    void default_package_selectors(const fs::path &root) {
        using hyprimate::backend::Case;
        using hyprimate::config::Style;
        for (const auto which : {Case::Open, Case::Close, Case::Move, Case::Resize})
            check(!hyprimate::backend::bundled_package_selector(Style::Swarm, which),
                "Swarm uses its own package route, not a generic Paper fallback");
        for (const auto style : {Style::Liquid,
                 Style::Paper,
                 Style::Cloth,
                 Style::Burn,
                 Style::Construction,
                 Style::Smoke})
            for (const auto &[which, event] : {std::pair{Case::Open, Event::Open},
                     std::pair{Case::Close, Event::Close},
                     std::pair{Case::Move, Event::Move},
                     std::pair{Case::Resize, Event::Resize}}) {
                for (const int version : {1, 2}) {
                    if (version == 2 && style != Style::Burn) continue;
                    const auto selector =
                        hyprimate::backend::bundled_package_selector(style, which, version);
                    if (!selector) continue;
                    const auto path = resolve_package_selection(*selector, root);
                    if (!path) throw std::runtime_error(std::string(*selector) + ": not installed");
                    const auto package = load_package(*path);
                    if (!package)
                        throw std::runtime_error(std::string(*selector) + ": " + package.error());
                    check(package->supports(event), "default package declares its case");
                }
            }
    }
}  // namespace

int main(int argc, char *const *argv) {
    try {
        check(argc >= 2, "expected the installed shader directory and generated package arguments");
        const fs::path root = argv[1];
        selectors();
        installed(root);
        for (int i = 2; i < argc; ++i) generated_package(root, argv[i]);
        default_package_selectors(root);
        std::cout << "PackageSelectionTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "PackageSelectionTests: " << error.what() << '\n';
        return 1;
    }
}

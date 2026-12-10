#include "shader/Package.hpp"
#include "shader/PackageSelection.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <unistd.h>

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
        ~Fixture() { std::error_code error; fs::remove_all(directory, error); }
    };

    void selectors() {
        Fixture fixture;
        const auto root = fixture.directory / "root";
        fs::create_directories(root / "sample");
        std::ofstream(root / "sample" / "effect.json") << "{}";
        std::ofstream(root / "sample" / "alternate.json") << "{}";
        std::ofstream(fixture.directory / "outside.json") << "{}";
        auto plain = resolve_package_selection("~/my/effect.json", root);
        check(plain && *plain == "~/my/effect.json", "ordinary paths pass through");
        auto unqualified = resolve_package_selection("sample", root);
        check(unqualified && *unqualified == "sample", "unqualified paths do not select bundled packages");
        auto standard = resolve_package_selection("bundled:sample", root);
        check(standard && fs::path(*standard) == fs::canonical(root / "sample" / "effect.json"), "default manifest");
        auto variant = resolve_package_selection("bundled:sample/alternate", root);
        check(variant && fs::path(*variant) == fs::canonical(root / "sample" / "alternate.json"), "variant manifest");
        for (const auto *invalid : {"bundled:", "bundled:../outside", "bundled:/sample", "bundled:sample/",
                 "bundled:sample/../outside", "bundled:sample/effect.json", "bundled:Sample", "bundled:missing"})
            check(!resolve_package_selection(invalid, root), "reject invalid or missing selector");
        fs::create_symlink(fixture.directory / "outside.json", root / "sample" / "escape.json");
        check(!resolve_package_selection("bundled:sample/escape", root), "reject manifest symlink escape");
        fs::create_directory_symlink(fixture.directory, root / "escape");
        check(!resolve_package_selection("bundled:escape/outside", root), "reject package symlink escape");
        check(!resolve_package_selection("bundled:sample", fixture.directory / "missing"), "missing root fails");
    }

    void installed(const fs::path &root, bool paper_staged, bool liquid_build_expected,
                   const fs::path &liquid_build_dir) {
        for (const auto *name : {"compute-particles", "compute-stencil", "cube", "depth", "diffusion",
                 "environment-emitter", "fade", "lava", "motion", "particles", "planet-hop", "private-blend",
                 "reactive-burn", "reactive-water", "refraction", "rotation", "wallpaper",
                 "workspace", "workspace-stack"})
            check(fs::is_directory(root / name), "installed package missing");

        // Also load every explicitly staged package and its named manifests.
        for (const auto &package_dir : fs::directory_iterator(root)) {
            if (!package_dir.is_directory()) continue;
            const auto &dir = package_dir.path();
            const auto name = dir.filename().string();
            bool found = false;
            for (const auto &entry : fs::directory_iterator(dir)) {
                if (entry.path().extension() != ".json") continue;
                found = true;
                const auto stem = entry.path().stem().string();
                const std::string selector = std::string("bundled:") + name + (stem == "effect" ? "" : "/" + stem);
                const auto resolved = resolve_package_selection(selector, root);
                check(bool(resolved), "installed selector resolution");
                auto selected = load_package(*resolved);
                auto explicit_path = load_package(entry.path().string());
                if (!selected) throw std::runtime_error(selector + ": " + selected.error());
                check(bool(explicit_path), "explicit installed manifest load");
                selected->path.clear();
                explicit_path->path.clear();
                check(*selected == *explicit_path, "selector and path have identical cache content");
            }
            check(found, "installed package has no manifests");
        }
        for (const auto &[name, event] : {std::pair{"fade", Event::Open},
                 std::pair{"rotation", Event::Workspace}, std::pair{"wallpaper", Event::Wallpaper}}) {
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
        const auto paper_path = resolve_package_selection("bundled:wasm-paper-crumple", root);
        check(bool(paper_path) == paper_staged, "Paper selector matches explicit staging");
        if (paper_staged) {
            const auto paper = load_package(*paper_path);
            check(paper && paper->supports(Event::Open), "installed Paper worker exposes Open");
            check(paper && paper->window_lifecycle &&
                      paper->window_lifecycle->worker_version == 3 &&
                      paper->window_lifecycle->handoff_bytes == hyprimate::paper_interaction_handoff::V3Bytes &&
                      paper->window_lifecycle->continue_open_to_close,
                  "installed Paper selector retains its handoff worker contract");
        }
        // The qualified Close default resolves bundled:wasm-liquid, so it must
        // be present in every ordinary install: built from checked-in sources,
        // or as an explicitly staged override when one was supplied.
        const auto liquid_path = resolve_package_selection("bundled:wasm-liquid", root);
        check(bool(liquid_path), "installed Liquid selector resolution");
        const auto liquid_dir = root / "wasm-liquid";
        for (const auto *asset : {"effect.json", "simulation.wasm", "surface-indices.u32le",
                 "liquid.vert", "meniscus.frag", "surface.frag"})
            check(fs::is_regular_file(liquid_dir / asset) && fs::file_size(liquid_dir / asset) > 0,
                  "installed Liquid runtime asset missing");
        auto liquid = load_package(*liquid_path);
        if (!liquid) throw std::runtime_error("bundled:wasm-liquid: " + liquid.error());
        check(liquid->supports(Event::Open) && liquid->supports(Event::Move) && liquid->supports(Event::Close),
              "installed Liquid selector supports Open, Move and Close");
        if (liquid_build_expected) {
            check(liquid->window_lifecycle &&
                      liquid->window_lifecycle->close_placement == WindowClosePlacement::Fixed,
                  "built Liquid uses the qualified fixed Close placement");
            auto built = load_package((liquid_build_dir / "effect.json").string());
            if (!built) throw std::runtime_error("wasm-liquid build package: " + built.error());
            liquid->path.clear();
            built->path.clear();
            check(*liquid == *built, "installed Liquid matches built package");
        }
    }

    void sheet_packages(const fs::path &installed_root, const fs::path &build_root) {
        struct Case {
            const char *name;
            Event event;
            bool transition;
            bool cloth;
        };
        constexpr Case cases[] = {
            {"wasm-cloth", Event::Move, false, true},
            {"wasm-cloth-resize", Event::Resize, false, true},
            {"wasm-cloth-transition", Event::Open, true, true},
            {"wasm-paper-worker", Event::Move, false, false},
            {"wasm-paper-resize", Event::Resize, false, false},
            {"wasm-paper-crumple", Event::Open, true, false},
        };
        Fixture external;
        for (const auto &test : cases) {
            const auto installed_dir = installed_root / test.name;
            const auto build_dir = build_root / test.name;
            const auto external_dir = external.directory / test.name;
            const auto resolved = resolve_package_selection(std::string("bundled:") + test.name, installed_root);
            check(bool(resolved), "installed sheet selector resolution");
            auto installed_package = load_package(*resolved);
            auto build_package = load_package((build_dir / "effect.json").string());
            if (!installed_package) throw std::runtime_error(std::string(test.name) + ": " + installed_package.error());
            if (!build_package) throw std::runtime_error(std::string(test.name) + ": " + build_package.error());
            fs::copy(installed_dir, external_dir, fs::copy_options::recursive);
            auto external_package = load_package((external_dir / "effect.json").string());
            if (!external_package) throw std::runtime_error(std::string(test.name) + ": " + external_package.error());
            for (const auto event : {Event::Open, Event::Close, Event::Move, Event::Resize,
                     Event::Workspace, Event::Wallpaper})
                check(installed_package->supports(event) ==
                          (event == test.event || (event == Event::Close && test.transition)),
                      "sheet package event capabilities");
            const auto &lifecycle = installed_package->window_lifecycle;
            check(lifecycle && lifecycle->worker_version == 3 && lifecycle->presentation_checkpoints &&
                      lifecycle->handoff_bytes && lifecycle->continue_open_to_close == test.transition,
                  "sheet package retains worker and continuation capabilities");
            for (const auto *asset : {"effect.json", "simulation.wasm"})
                check(fs::is_regular_file(installed_dir / asset), "sheet runtime asset missing");
            if (test.cloth) {
                for (const auto *asset : {"cloth.vert", "cloth.frag"})
                    check(fs::is_regular_file(installed_dir / asset), "cloth runtime asset missing");
            } else {
                for (const auto *asset : {"paper-common.glsl", "paper.vert", "paper.frag", "present.frag",
                         "shadow-depth.vert", "shadow-depth.frag", "desktop-shadow.vert", "desktop-shadow.frag"})
                    check(fs::is_regular_file(installed_dir / asset), "paper runtime asset missing");
                if (!test.transition)
                    check(fs::is_regular_file(installed_dir / "surface-indices.u32le"), "paper indices missing");
            }
            installed_package->path.clear();
            build_package->path.clear();
            external_package->path.clear();
            check(*installed_package == *build_package && *installed_package == *external_package,
                  "build, installed and external packages have identical content");
            check(fs::remove(external_dir / (test.cloth ? "cloth.vert" : "paper.frag")), "remove copied asset");
            check(!load_package((external_dir / "effect.json").string()), "missing copied shader must fail to load");
        }
    }
}

int main(int argc, char **argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--sheet") {
            sheet_packages(argv[2], argv[3]);
        } else {
            check(argc == 5, "expected installed shader directory and package build options");
            selectors();
            installed(argv[1], std::string_view(argv[2]) == "ON",
                      std::string_view(argv[3]) != "ON", argv[4]);
        }
        std::cout << "PackageSelectionTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "PackageSelectionTests: " << error.what() << '\n';
        return 1;
    }
}

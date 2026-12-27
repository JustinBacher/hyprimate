#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

#include "shader/BackendParameterValues.hpp"

namespace {
    using namespace hyprimate::backend;
    namespace shader = hyprimate::shader;

    void check(bool condition, const char *message) {
        if (!condition) throw std::runtime_error(message);
    }

    double float_param(
        const shader::Values &values, const shader::Package &package, const char *name) {
        for (std::size_t i = 0; i < package.parameters.size(); ++i)
            if (package.parameters[i].name == name) return values[i].numbers[0];
        throw std::runtime_error(std::string{"missing param "} + name);
    }

    void named_parameters() {
        shader::Package package;
        package.parameters = {
            {"crumpliness", real_value(0.5), 0.0, 1.0},
            {"duration_ms", real_value(600.0), 0.0, 100000.0},
            {"crumple_size", real_value(0.2), 0.0, 0.45},
            {"shading", int_value(1), 0.0, 7.0},
        };
        auto values = shader::parameter_values(package, "{}");
        check(bool(values), "defaults build");

        check(apply_named_parameter(package, *values, "crumpliness", real_value(0.9)),
            "declared name applies");
        check(std::abs(float_param(*values, package, "crumpliness") - 0.9F) < 1e-6F,
            "applied value landed");
        check(!apply_named_parameter(package, *values, "no_such_parameter", real_value(1.0)),
            "undeclared name ignored");
        check(!apply_named_parameter(package, *values, "crumpliness", bool_value(true)),
            "type mismatch ignored");
        check(apply_named_parameter(package, *values, "duration_ms", int_value(800)),
            "int coerces to float parameter");
        check(std::abs(float_param(*values, package, "duration_ms") - 800.F) < 1e-3F,
            "coerced value landed");
        check(apply_named_parameter(package, *values, "crumple_size", real_value(5.0)),
            "out-of-range applies clamped");
        check(float_param(*values, package, "crumple_size") <= 0.45F, "value clamped to range");

        // Float -> int coercion is guarded before conversion: only finite,
        // integral, in-int-range values apply, and rejections do not mutate.
        const auto shadingIt =
            std::ranges::find(package.parameters, std::string{"shading"}, &shader::Parameter::name);
        const auto shadingIndex = static_cast<std::size_t>(shadingIt - package.parameters.begin());
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "integral float coerces to int parameter");
        check((*values)[shadingIndex] == int_value(3), "coerced int landed");
        check(apply_named_parameter(package, *values, "shading", real_value(999.0)),
            "out-of-range integral float applies clamped");
        check((*values)[shadingIndex] == int_value(7), "coerced int clamped to range");
        check(apply_named_parameter(package, *values, "shading", real_value(3.0)),
            "reset shading for rejection checks");
        const auto shadingBefore = (*values)[shadingIndex];
        const double rejected[] = {std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            3.0e9,
            -3.0e9,
            2147483648.0,
            2.5,
            -2.5};
        for (const double bad : rejected) {
            check(!apply_named_parameter(package, *values, "shading", real_value(bad)),
                "nonfinite/fractional/overflow float rejected for int parameter");
            check((*values)[shadingIndex] == shadingBefore,
                "rejected float->int conversion leaves value unchanged");
        }
    }

    void explicit_parameters() {
        shader::Package package;
        package.parameters = {{"shading", int_value(1), 0.0, 7.0}};
        const auto escaped = shader::parameter_values(package, R"({"shad\u0069ng":5})");
        check(escaped && escaped->at(0) == int_value(5), "escaped key decodes to shading");
        check(!shader::parameter_values(package, R"({"shading":})"), "malformed JSON rejected");
        check(!shader::parameter_values(package, R"({"unknown":1})"), "unknown key rejected");
    }

    void planet_hop_captures() {
        for (const std::string name :
            {"effect", "effect-live-layers", "effect-wide", "effect-wide-live-layers"}) {
            const auto package = shader::load_package(
                HYPRIMATE_SHADER_EXAMPLES "/planet-hop/planet-hop/" + name + ".json");
            check(package && package->supports(shader::Event::Workspace) &&
                      package->workspace_capture.profile ==
                          shader::WorkspaceCaptureProfile::SceneStack,
                "Planet Hop models compositing with the captured workspace stack");
            check(package->workspace_capture.live_layers == name.ends_with("live-layers"),
                "Only HUD overlays use native live shell replay");
            check(package->workspace_capture.scene == (name.contains("wide")
                                                              ? shader::WorkspaceScene::ItemCards
                                                              : shader::WorkspaceScene::None),
                "Only wide layouts use individually captured scene items");
        }
    }
}  // namespace

int main() {
    try {
        named_parameters();
        explicit_parameters();
        planet_hop_captures();
        std::cout << "BackendParameterValuesTests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "BackendParameterValuesTests: " << error.what() << '\n';
        return 1;
    }
}

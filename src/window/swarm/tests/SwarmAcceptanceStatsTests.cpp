#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <stdexcept>
#include <vector>

#include "SwarmAcceptanceStats.hpp"

namespace {
    int failures = 0;
#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                                        \
        }                                                                                      \
    } while (false)

    template <typename F>
    bool throws_invalid(F &&function) {
        try {
            function();
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    }
}  // namespace

int main() {
    try {
        using namespace swarm_acceptance;
        const std::array<std::uint8_t, 16> native{
            0, 10, 20, 0, 20, 20, 20, 1, 255, 4, 5, 255, 10, 10, 10, 128};
        const std::array<std::uint8_t, 16> package{
            3, 10, 20, 0, 20, 20, 20, 1, 246, 4, 5, 255, 2, 10, 10, 0};
        const auto pixels = compare_rgba(native, package);
        CHECK(pixels.max == 128);
        CHECK(pixels.mean == 35.0);
        CHECK(pixels.p999 == 128);
        CHECK(pixels.over2 == 0.75);
        CHECK(pixels.over8 == 0.5);
        CHECK(pixels.covered_native == 3 && pixels.covered_package == 2 && pixels.pixels == 4);

        const std::array<std::uint8_t, 16> thresholdNative{
            0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
        const std::array<std::uint8_t, 16> thresholdPackage{
            2, 0, 0, 1, 3, 0, 0, 1, 8, 0, 0, 1, 9, 0, 0, 1};
        const auto threshold = compare_rgba(thresholdNative, thresholdPackage);
        CHECK(threshold.max == 9 && threshold.mean == 5.5);
        CHECK(threshold.over2 == 0.75);
        CHECK(threshold.over8 == 0.25);

        std::array<std::uint8_t, 4000> edge_native{}, edge_package{};
        for (std::size_t pixel = 0; pixel < 1000; ++pixel)
            edge_native[pixel * 4] = pixel == 999 ? 10 : 1;
        const auto edge = compare_rgba(edge_native, edge_package);
        CHECK(edge.p999 == 1 && edge.max == 10 && edge.mean == 1.009);

        std::array<std::uint8_t, 4000> gate_native{}, gate_package{};
        for (std::size_t pixel = 0; pixel < 1000; ++pixel)
            gate_native[pixel * 4] = gate_package[pixel * 4] = 20;
        gate_package[0] = 28;
        CHECK(perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package[0] = 29;
        CHECK(!perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package[0] = 20;
        for (std::size_t pixel = 0; pixel < 250; ++pixel) gate_package[pixel * 4] = 21;
        CHECK(perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package[250 * 4] = 21;
        CHECK(!perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package = gate_native;
        gate_package[0] = 26;
        CHECK(perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package[4] = 26;
        CHECK(!perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_native.fill(0);
        gate_package.fill(0);
        CHECK(perceptual_gate(compare_rgba(gate_native, gate_package)));
        gate_package[0] = 1;
        CHECK(!perceptual_gate(compare_rgba(gate_native, gate_package)));

        const std::array<std::uint8_t, 0> empty{};
        const std::array<std::uint8_t, 3> malformed{};
        const std::array<std::uint8_t, 4> one{};
        CHECK(throws_invalid([&] { compare_rgba(empty, empty); }));
        CHECK(throws_invalid([&] { compare_rgba(one, empty); }));
        CHECK(throws_invalid([&] { compare_rgba(malformed, malformed); }));

        std::vector<double> ordered(100);
        for (std::size_t i = 0; i < ordered.size(); ++i) ordered[i] = static_cast<double>(i);
        CHECK(percentile(ordered, 0.50) == 50);
        CHECK(percentile(ordered, 0.95) == 95);
        CHECK(percentile(ordered, 0.99) == 99);
        const std::array<double, 4> timings{3, 1, 4, 2};
        const auto summary = summarize(timings);
        CHECK(summary.p50 == 3 && summary.p95 == 4 && summary.p99 == 4);
        CHECK(throws_invalid([] { percentile({}, 0.5); }));
        CHECK(throws_invalid([&] { percentile(ordered, -0.01); }));
        CHECK(throws_invalid([&] { percentile(ordered, 1.01); }));
        CHECK(
            throws_invalid([&] { percentile(ordered, std::numeric_limits<double>::infinity()); }));
        CHECK(throws_invalid([] { summarize(std::span<const double>{}); }));
        const std::array<double, 1> invalidTiming{-1};
        CHECK(throws_invalid([&] { summarize(invalidTiming); }));
        const std::array<double, 1> nanTiming{std::numeric_limits<double>::quiet_NaN()};
        CHECK(throws_invalid([&] { summarize(nanTiming); }));

        CHECK(timing_pass({1.0, 2.0, 3.0}, {1.10, 2.0, 99.0}));
        CHECK(!timing_pass({1.0, 2.0, 3.0}, {1.100001, 2.0, 3.0}));
        CHECK(!timing_pass({1.0, 2.0, 3.0}, {1.0, 2.000001, 3.0}));
        CHECK(!timing_pass({-1, 2, 3}, {1, 2, 3}));
        CHECK(!timing_pass({1, std::numeric_limits<double>::infinity(), 3}, {1, 2, 3}));
        return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    } catch (...) {
        std::fprintf(stderr, "non-std exception escaped main\n");
        return EXIT_FAILURE;
    }
}

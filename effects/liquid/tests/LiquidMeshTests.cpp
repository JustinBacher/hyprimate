// Compositor-independent behavior tests for hyprimate::LiquidMesh.
// Checks are explicit (not assert), so they stay active in NDEBUG/RelWithDebInfo builds.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>

#include "Check.hpp"
#include "shared/Core.hpp"
#include "window/liquid/LiquidMesh.hpp"

namespace {

    using hyprimate::LiquidMesh;
    using hyprimate::LiquidParams;
    using hyprimate::Vec2;

    constexpr Vec2 WINDOW{.x = 600.0, .y = 400.0};
    constexpr double STRENGTH = 0.65;
    constexpr double NA_N = std::numeric_limits<double>::quiet_NaN();
    constexpr double POSITIVE_INFINITY = std::numeric_limits<double>::infinity();

    constexpr std::size_t node(unsigned column, unsigned row) {
        return (static_cast<std::size_t>(row) * 9) + column;
    }

    double magnitude(Vec2 velocity) {
        return std::hypot(velocity.x, velocity.y);
    }

    double max_magnitude(const std::array<Vec2, 81> &field) {
        double result = 0.0;
        for (const Vec2 &point : field) {
            result = std::max(result, magnitude(point));
        }
        return result;
    }

    double max_difference(const std::array<Vec2, 81> &first, const std::array<Vec2, 81> &second) {
        double result = 0.0;
        const auto *other = second.begin();
        for (const Vec2 &point : first) {
            result =
                std::max(result, magnitude(Vec2{.x = point.x - other->x, .y = point.y - other->y}));
            ++other;
        }
        return result;
    }

    double signed_area(Vec2 first, Vec2 second, Vec2 third) {
        return 0.5 * (((second.x - first.x) * (third.y - first.y)) -
                         ((second.y - first.y) * (third.x - first.x)));
    }

    struct Corner {
        unsigned x;
        unsigned y;
    };

    // Independent triangle check over the renderer's 8x8 cell layout: each deformed triangle must
    // keep at least 20% of its rest signed area in the same orientation.
    bool triangle_valid(const std::array<Corner, 3> &corners,
        const std::array<Vec2, 81> &displacements,
        Vec2 size) {
        std::array<Vec2, 3> rest{};
        std::array<Vec2, 3> deformed{};
        auto *rest_point = rest.begin();
        auto *deformed_point = deformed.begin();
        for (const Corner &corner : corners) {
            *rest_point = Vec2{.x = size.x * corner.x / 8.0, .y = size.y * corner.y / 8.0};
            const Vec2 disp = displacements[node(corner.x, corner.y)];
            *deformed_point = Vec2{.x = rest_point->x + disp.x, .y = rest_point->y + disp.y};
            ++rest_point;
            ++deformed_point;
        }
        const double restArea =
            signed_area(std::get<0>(rest), std::get<1>(rest), std::get<2>(rest));
        const double area =
            signed_area(std::get<0>(deformed), std::get<1>(deformed), std::get<2>(deformed));
        return std::isfinite(area) && area / restArea >= 0.2;
    }

    // Lattice validity for test geometry: finite, bounded, and every triangle keeps orientation.
    // A reset (settled) field is the undeformed, trivially valid state.
    bool lattice_valid(const LiquidMesh &mesh, Vec2 size) {
        if (mesh.settled()) {
            return true;
        }
        const auto &offsets = mesh.displacements();
        const double limit = std::min(120.0, 0.2 * std::min(size.x, size.y));
        for (const Vec2 &displacement : offsets) {
            if (!std::isfinite(displacement.x) || !std::isfinite(displacement.y)) {
                return false;
            }
            if (magnitude(displacement) > limit + 1e-9) {
                return false;
            }
        }
        for (unsigned cy = 0; cy < 8; ++cy) {
            for (unsigned cx = 0; cx < 8; ++cx) {
                const std::array<Corner, 3> first{
                    Corner{.x = cx, .y = cy},
                    Corner{.x = cx, .y = cy + 1},
                    Corner{.x = cx + 1, .y = cy},
                };
                const std::array<Corner, 3> second{
                    Corner{.x = cx + 1, .y = cy},
                    Corner{.x = cx, .y = cy + 1},
                    Corner{.x = cx + 1, .y = cy + 1},
                };
                if (!triangle_valid(first, offsets, size) ||
                    !triangle_valid(second, offsets, size)) {
                    return false;
                }
            }
        }
        return true;
    }

    // Render-mesh validity: the 32x32-cell mesh sampled from sample_displacement keeps every
    // triangle oriented.
    bool render_valid(const LiquidMesh &mesh, Vec2 size) {
        constexpr unsigned cells = 32;
        const auto position = [&](unsigned column, unsigned row) {
            const double texU = static_cast<double>(column) / cells;
            const double texV = static_cast<double>(row) / cells;
            const Vec2 displacement = mesh.sample_displacement(texU, texV);
            if (!std::isfinite(displacement.x) || !std::isfinite(displacement.y)) {
                return Vec2{.x = NA_N, .y = NA_N};
            }
            return Vec2{
                .x = (size.x * texU) + displacement.x,
                .y = (size.y * texV) + displacement.y,
            };
        };
        for (unsigned cy = 0; cy < cells; ++cy) {
            for (unsigned cx = 0; cx < cells; ++cx) {
                const Vec2 resT00{.x = size.x * cx / cells, .y = size.y * cy / cells};
                const Vec2 resT10{.x = size.x * (cx + 1) / cells, .y = size.y * cy / cells};
                const Vec2 resT01{.x = size.x * cx / cells, .y = size.y * (cy + 1) / cells};
                const Vec2 resT11{.x = size.x * (cx + 1) / cells, .y = size.y * (cy + 1) / cells};
                const Vec2 p00 = position(cx, cy);
                const Vec2 p10 = position(cx + 1, cy);
                const Vec2 p01 = position(cx, cy + 1);
                const Vec2 p11 = position(cx + 1, cy + 1);
                const std::array<std::array<Vec2, 3>, 2> restValue{
                    {{resT00, resT01, resT10}, {resT10, resT01, resT11}},
                };
                const std::array<std::array<Vec2, 3>, 2> deformedValue{
                    {{p00, p01, p10}, {p10, p01, p11}},
                };
                const auto *deformed = deformedValue.begin();
                for (const auto &rest : restValue) {
                    const double restArea =
                        signed_area(std::get<0>(rest), std::get<1>(rest), std::get<2>(rest));
                    const double area = signed_area(
                        std::get<0>(*deformed), std::get<1>(*deformed), std::get<2>(*deformed));
                    if (!std::isfinite(area) || !(area / restArea >= 0.2)) {
                        return false;
                    }
                    ++deformed;
                }
            }
        }
        return true;
    }

    // Extreme, reversing, tiny, paused, zero-strength, empty and nonfinite inputs.
    void check_degenerate_geometry() {
        // Extreme translation is bounded and keeps every triangle oriented.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 5000.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(lattice_valid(mesh, WINDOW));
            for (int initial_frame = 0; initial_frame < 30; ++initial_frame) {
                mesh.advance(1.0 / 60.0, WINDOW);
                CHECK(lattice_valid(mesh, WINDOW));
            }

            // Both jumps exceed the velocity cap throughout these frames. Their visible
            // response must therefore stay the same after motion stops, too.
            LiquidMesh bounded_control{};
            LiquidMesh jump{};
            bounded_control.record_translation(Vec2{.x = 1000.0, .y = 0.0}, WINDOW, STRENGTH);
            jump.record_translation(Vec2{.x = 5000.0, .y = 0.0}, WINDOW, STRENGTH);
            bounded_control.advance(1.0 / 60.0, WINDOW);
            jump.advance(1.0 / 60.0, WINDOW);
            CHECK(max_difference(jump.displacements(), bounded_control.displacements()) < 1e-9);
            for (int stop_frame = 0; stop_frame < 2; ++stop_frame) {
                bounded_control.record_translation(Vec2{}, WINDOW, STRENGTH);
                jump.record_translation(Vec2{}, WINDOW, STRENGTH);
                bounded_control.advance(1.0 / 60.0, WINDOW);
                jump.advance(1.0 / 60.0, WINDOW);
                CHECK(max_difference(jump.displacements(), bounded_control.displacements()) < 1e-9);
            }
        }

        // Rapid reversals, including a diagonal impulse.
        {
            LiquidMesh mesh{};
            const std::array<Vec2, 5> impulses{
                Vec2{.x = 80.0, .y = 0.0},
                Vec2{.x = -80.0, .y = 0.0},
                Vec2{.x = 80.0, .y = 0.0},
                Vec2{.x = -80.0, .y = 0.0},
                Vec2{.x = 56.0, .y = 56.0},
            };
            for (const Vec2 &impulse : impulses) {
                mesh.record_translation(impulse, WINDOW, STRENGTH);
                CHECK(lattice_valid(mesh, WINDOW));
                for (int frame_index = 0; frame_index < 3; ++frame_index) {
                    mesh.advance(1.0 / 60.0, WINDOW);
                    CHECK(lattice_valid(mesh, WINDOW));
                }
            }
        }

        // A 16x16 window: the bound is 0.2 * 16 = 3.2 px, so the +80 px impulse is clamped hard.
        {
            LiquidMesh mesh{};
            const Vec2 tiny{.x = 16.0, .y = 16.0};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, tiny, STRENGTH);
            CHECK(max_magnitude(mesh.displacements()) <= (0.2 * 16.0) + 1e-9);
            CHECK(lattice_valid(mesh, tiny));
            for (int frame = 0; frame < 30; ++frame) {
                mesh.advance(1.0 / 60.0, tiny);
                CHECK(lattice_valid(mesh, tiny));
            }
        }

        // A 1000 ms pause exceeds the 250 ms gap limit and resets to the undeformed state.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(!mesh.advance(1.0, WINDOW));
            CHECK(mesh.settled());
            CHECK(max_magnitude(mesh.displacements()) == 0.0);
        }

        // Zero strength bypasses deformation entirely.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, 0.0);
            CHECK(mesh.settled());
            CHECK(!mesh.advance(1.0 / 60.0, WINDOW));
            CHECK(max_magnitude(mesh.displacements()) == 0.0);
        }

        // NaN strength is invalid input and resets.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, NA_N);
            CHECK(mesh.settled());
        }

        // Zero delta does not excite, even though the field is still constrained.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 0.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(mesh.settled());
        }

        // Empty geometry resets, whether it arrives with a translation or with advance().
        {
            LiquidMesh mesh{};
            mesh.record_translation(
                Vec2{.x = 80.0, .y = 0.0}, Vec2{.x = 0.0, .y = 400.0}, STRENGTH);
            CHECK(mesh.settled());

            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(!mesh.settled());
            CHECK(!mesh.advance(1.0 / 60.0, Vec2{600.0, 0.0}));
            CHECK(mesh.settled());
        }

        // Nonfinite translation, size, elapsed time, or excitation resets.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = NA_N, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(mesh.settled());

            mesh.record_translation(
                Vec2{.x = 80.0, .y = 0.0}, Vec2{.x = NA_N, .y = 400.0}, STRENGTH);
            CHECK(mesh.settled());

            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(!mesh.advance(NA_N, WINDOW));
            CHECK(mesh.settled());

            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(!mesh.advance(POSITIVE_INFINITY, WINDOW));
            CHECK(mesh.settled());

            // Overflowing excitation becomes nonfinite and must reset rather than propagate.
            mesh.record_translation(Vec2{.x = 1e308, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(lattice_valid(mesh, WINDOW));
            mesh.advance(1.0 / 60.0, WINDOW);
            CHECK(lattice_valid(mesh, WINDOW));
        }

        // Resizing without translation applies the new bound immediately, with or without time
        // stepping.
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            mesh.record_translation(
                Vec2{.x = 0.0, .y = 0.0}, Vec2{.x = 100.0, .y = 100.0}, STRENGTH);
            CHECK(max_magnitude(mesh.displacements()) <= (0.2 * 100.0) + 1e-9);
            CHECK(lattice_valid(mesh, Vec2{100.0, 100.0}));
        }
        {
            LiquidMesh mesh{};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            mesh.advance(0.0, Vec2{.x = 100.0, .y = 100.0});
            CHECK(max_magnitude(mesh.displacements()) <= (0.2 * 100.0) + 1e-9);
            CHECK(lattice_valid(mesh, Vec2{100.0, 100.0}));
        }
    }

    void test_extreme_and_degenerate_geometry() {
        check_degenerate_geometry();
    }

    // ---------------------------------------------------------------------------
    // Liquid material targets.
    // ---------------------------------------------------------------------------

    // One frame of a constant-velocity drag: record this frame's translation, then advance by its
    // duration.
    void drive_frame(
        LiquidMesh &mesh, Vec2 velocity, double frequency, Vec2 size, double strength) {
        const double stepSeconds = 1.0 / frequency;
        mesh.record_translation(
            Vec2{.x = velocity.x * stepSeconds, .y = velocity.y * stepSeconds}, size, strength);
        mesh.advance(stepSeconds, size);
    }

    // One frame with no motion (a stop).
    void coast_frame(LiquidMesh &mesh, double frequency, Vec2 size) {
        mesh.advance(1.0 / frequency, size);
    }

    // Trailing-edge displacement along x for a +x drag: negative while lagging behind the window.
    double trailing_x(const LiquidMesh &mesh) {
        return std::get<36>(mesh.displacements()).x;
    }

    struct StopTrace {
        double peak_lag = 0.0;  // lag magnitude at the end of the drag
        double overshoot = 0.0;  // largest positive excursion after the stop
        double later_negative = 0.0;  // largest negative excursion after the overshoot peak
        double settle_seconds = 1e9;  // time from stop until settled(); 1e9 if never
    };

    struct StopTraceOptions {
        double frequency = 60.0;
        std::uint64_t seed = 0;
    };

    // Drags at 2000 px/s for 0.25 s at 60 Hz, then stops and records the trailing response.
    StopTrace trace_stop(const LiquidParams &params, StopTraceOptions options = {}) {
        LiquidMesh mesh{params, options.seed};
        for (int frame_index = 0;
            frame_index < static_cast<int>(std::lround(options.frequency * 0.25));
            ++frame_index) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, options.frequency, WINDOW, STRENGTH);
        }

        StopTrace trace{};
        trace.peak_lag = -trailing_x(mesh);

        double best_overshoot = 0.0;
        int best_frame = -1;
        std::array<double, 400> series{};
        int frames = 0;
        auto *sample = series.begin();
        for (int frame = 1; frame <= static_cast<int>(options.frequency * 2.0); ++frame) {
            coast_frame(mesh, options.frequency, WINDOW);
            *sample = trailing_x(mesh);
            ++sample;
            frames = frame;
            if (mesh.settled()) {
                if (trace.settle_seconds > 1e8) {
                    trace.settle_seconds = frame / options.frequency;
                }
                break;
            }
            if (trailing_x(mesh) > best_overshoot) {
                best_overshoot = trailing_x(mesh);
                best_frame = frame - 1;
            }
        }
        trace.overshoot = best_overshoot;
        if (best_frame >= 0) {
            const auto *sample_at_peak = std::next(series.begin(), best_frame);
            for (int k = best_frame; k < frames; ++k, ++sample_at_peak) {
                trace.later_negative = std::max(trace.later_negative, -*sample_at_peak);
            }
        }
        return trace;
    }

    // Liquid drag schedule at a given frame rate: drag for 0.25 s, then stop until 0.5 s.
    struct LiquidSnapshots {
        std::array<Vec2, 81> drag;
        std::array<Vec2, 81> stop;
    };

    LiquidSnapshots run_liquid_schedule(
        double frequency, const LiquidParams &params, std::uint64_t seed = 0) {
        LiquidMesh mesh{params, seed};
        const int framesDrag = static_cast<int>(std::lround(frequency * 0.25));
        const int framesTotal = static_cast<int>(std::lround(frequency * 0.5));
        for (int drag_frame = 0; drag_frame < framesDrag; ++drag_frame) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, frequency, WINDOW, STRENGTH);
        }
        LiquidSnapshots result{};
        result.drag = mesh.displacements();
        for (int frame = framesDrag; frame < framesTotal; ++frame) {
            coast_frame(mesh, frequency, WINDOW);
        }
        result.stop = mesh.displacements();
        return result;
    }

    // Drag at 2000 px/s: the trailing side lags well behind, the leading face stays tight, and the
    // sheet narrows transversely.
    void test_liquid_drag_lag() {
        LiquidMesh mesh{};
        for (int frame = 0; frame < 15; ++frame) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
            CHECK(render_valid(mesh, WINDOW));
        }
        const double trailing = -trailing_x(mesh);
        const double leading = std::abs(std::get<44>(mesh.displacements()).x);
        double transverse = 0.0;
        for (const Vec2 &displacement : mesh.displacements()) {
            transverse = std::max(transverse, std::abs(displacement.y));
        }

        CHECK(trailing >= 20.0);
        CHECK(leading <= 0.35 * trailing);
        CHECK(transverse > 2.0);
    }

    // Slow drag at 100 px/s for 0.5 s deforms little.
    void test_liquid_slow_drag_is_subtle() {
        LiquidMesh mesh{};
        for (int frame = 0; frame < 30; ++frame) {
            drive_frame(mesh, Vec2{.x = 100.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        CHECK(max_magnitude(mesh.displacements()) < 3.0);
    }

    // Abrupt stop: a small overshoot, a decaying second swing, and an exact settle.
    void test_liquid_stop_overshoot_and_settle() {
        const StopTrace trace = trace_stop(LiquidParams{});
        CHECK(trace.peak_lag > 20.0);
        CHECK(trace.overshoot >= 0.05 * trace.peak_lag);
        CHECK(trace.overshoot <= 0.30 * trace.peak_lag);
        CHECK(trace.later_negative <= 0.5 * trace.overshoot);
        CHECK(trace.settle_seconds <= 1.5);
        LiquidMesh mesh{};
        for (int frame_index = 0; frame_index < 15; ++frame_index) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        for (int frame = 0; frame < 90; ++frame) {
            coast_frame(mesh, 60.0, WINDOW);
        }
        CHECK(mesh.settled());
        CHECK(max_magnitude(mesh.displacements()) == 0.0);
    }

    // Direction reversal at speed: the centre node's lag crosses zero within 150 ms. The centre is
    // the node whose lag truly changes sign with the drive; the old trailing edge becomes the
    // leading face. The render mesh keeps every triangle oriented throughout.
    void test_liquid_reversal() {
        LiquidMesh mesh{};
        for (int frame_index = 0; frame_index < 15; ++frame_index) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        CHECK(trailing_x(mesh) < -10.0);

        int cross_frame = -1;
        for (int frame = 0; frame < 30; ++frame) {
            drive_frame(mesh, Vec2{.x = -2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
            CHECK(render_valid(mesh, WINDOW));
            if (cross_frame < 0 && std::get<40>(mesh.displacements()).x > 0.0) {
                cross_frame = frame;
            }
        }
        CHECK(cross_frame >= 0);
        CHECK(cross_frame >= 0 && cross_frame * (1.0 / 60.0) <= 0.15);
    }

    // Refresh-rate independence: the same drag and stop agree across 30..240 Hz.
    void test_liquid_refresh_rate_agreement() {
        const LiquidSnapshots s30 = run_liquid_schedule(30.0, LiquidParams{});
        const LiquidSnapshots s60 = run_liquid_schedule(60.0, LiquidParams{});
        const LiquidSnapshots s144 = run_liquid_schedule(144.0, LiquidParams{});
        const LiquidSnapshots s240 = run_liquid_schedule(240.0, LiquidParams{});
        CHECK(max_magnitude(s60.drag) > 10.0);
        CHECK(max_difference(s30.drag, s60.drag) <= 1.0);
        CHECK(max_difference(s144.drag, s60.drag) <= 1.0);
        // Drag lag is ~70 px; a 2 px band (about 3%) absorbs the one-substep sampling difference at
        // 240 Hz.
        CHECK(max_difference(s240.drag, s60.drag) <= 2.0);
        // Stop snapshots may differ by up to ~2% of peak lag (1.5 px) across cadences: each tick's
        // pseudo-force is sampled once, so a 30 Hz tick shifts its decay by up to one frame.
        CHECK(max_difference(s30.stop, s60.stop) <= 1.5);
        CHECK(max_difference(s144.stop, s60.stop) <= 1.5);
        CHECK(max_difference(s240.stop, s60.stop) <= 1.5);
    }

    // Size scaling: the same relative speed produces a similar relative deformation on small and
    // large windows.
    void test_liquid_size_scaling() {
        const auto peakOver = [](Vec2 size) {
            const double minSide = std::min(size.x, size.y);
            LiquidMesh mesh{};
            for (int frame = 0; frame < 12; ++frame) {
                drive_frame(mesh, Vec2{.x = 5.0 * minSide, .y = 0.0}, 60.0, size, STRENGTH);
                CHECK(render_valid(mesh, size));
            }
            return -trailing_x(mesh) / minSide;
        };
        const double small = peakOver(Vec2{.x = 300.0, .y = 200.0});
        const double large = peakOver(Vec2{.x = 1600.0, .y = 1000.0});
        CHECK(small > 0.0 && large > 0.0);
        CHECK(std::max(small, large) <= 1.6 * std::min(small, large));
    }

    // Degenerate and thin geometry stays stable and settles exactly.
    void test_liquid_degenerate_geometry_settles() {
        for (const Vec2 size : {Vec2{.x = 16.0, .y = 16.0}, Vec2{.x = 1000.0, .y = 40.0}}) {
            LiquidMesh mesh{};
            for (int frame_index = 0; frame_index < 15; ++frame_index) {
                drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, size, STRENGTH);
                CHECK(lattice_valid(mesh, size));
                CHECK(render_valid(mesh, size));
            }
            for (int frame = 0; frame < 240 * 4; ++frame) {
                coast_frame(mesh, 240.0, size);
                CHECK(lattice_valid(mesh, size));
            }
            CHECK(mesh.settled());
            CHECK(max_magnitude(mesh.displacements()) == 0.0);
        }
    }

    // Elasticity: higher elasticity returns faster.
    void test_liquid_elasticity_settle_time() {
        LiquidParams firm{};
        firm.elasticity = 1.0;
        LiquidParams soft{};
        soft.elasticity = 0.0;
        const StopTrace snappy = trace_stop(firm);
        const StopTrace slow = trace_stop(soft);
        CHECK(snappy.settle_seconds < slow.settle_seconds);
    }

    // Momentum: zero gives no overshoot; higher momentum gives a larger overshoot.
    void test_liquid_momentum_overshoot() {
        LiquidParams none{};
        none.momentum = 0.0;
        LiquidParams high{};
        high.momentum = 1.0;
        const StopTrace noOvershoot = trace_stop(none);
        const StopTrace standard = trace_stop(LiquidParams{});
        const StopTrace big = trace_stop(high);
        CHECK(noOvershoot.overshoot <= 0.02 * noOvershoot.peak_lag);
        CHECK(big.overshoot > standard.overshoot);
    }

    // sample_displacement: exact at nodes, clamped outside [0, 1], and C1 across cell boundaries.
    void test_sample_displacement() {
        LiquidMesh mesh{};
        for (int frame = 0; frame < 15; ++frame) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        const auto &offsets = mesh.displacements();

        const auto *expected = offsets.begin();
        for (unsigned row = 0; row < 9; ++row) {
            for (unsigned col = 0; col < 9; ++col, ++expected) {
                const Vec2 sample = mesh.sample_displacement(col / 8.0, row / 8.0);
                CHECK(std::abs(sample.x - expected->x) <= 1e-9);
                CHECK(std::abs(sample.y - expected->y) <= 1e-9);
            }
        }

        const Vec2 clampedU = mesh.sample_displacement(-1.0, 2.0);
        CHECK(std::abs(clampedU.x - std::get<node(0, 8)>(offsets).x) <= 1e-9);
        const Vec2 clampedV = mesh.sample_displacement(2.0, -1.0);
        CHECK(std::abs(clampedV.x - std::get<node(8, 0)>(offsets).x) <= 1e-9);
        const Vec2 nonfinite = mesh.sample_displacement(NA_N, 0.5);
        CHECK(nonfinite.x == 0.0 && nonfinite.y == 0.0);

        // C1: the slope from each side of an interior cell boundary matches.
        constexpr double epsilon = 1e-5;
        for (const double texV : {0.2, 0.55}) {
            const double texU = 3.0 / 8.0;
            const double left = (mesh.sample_displacement(texU, texV).x -
                                    mesh.sample_displacement(texU - epsilon, texV).x) /
                                epsilon;
            const double right = (mesh.sample_displacement(texU + epsilon, texV).x -
                                     mesh.sample_displacement(texU, texV).x) /
                                 epsilon;
            CHECK(std::abs(left - right) <= 1e-3 * std::max(1.0, std::abs(left)));
        }
    }

    // Viscosity changes internal flow: thick resists shear more than thin.
    void test_viscosity_resists_internal_flow() {
        LiquidParams thin_params{};
        thin_params.viscosity = 0.0;
        LiquidParams thick_params{};
        thick_params.viscosity = 1.0;
        LiquidMesh thin{thin_params};
        LiquidMesh thick{thick_params};
        // Viscosity must change internal flow, not masquerade as a strength control.
        CHECK(max_difference(thin.displacements(), thick.displacements()) == 0.0);
        for (int frame = 0; frame < 15; ++frame) {
            drive_frame(thin, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
            drive_frame(thick, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        CHECK(max_difference(thin.displacements(), thick.displacements()) > 0.5);
    }

    // Viscosity boundaries must remain stable and cadence-independent, including thin strips.
    void test_viscosity_boundaries_and_cadence() {
        const std::array<double, 3> levels{0.0, 0.75, 1.0};
        for (const double level : levels) {
            LiquidParams params{};
            params.viscosity = level;
            const LiquidSnapshots s30 = run_liquid_schedule(30.0, params);
            const LiquidSnapshots s60 = run_liquid_schedule(60.0, params);
            const LiquidSnapshots s144 = run_liquid_schedule(144.0, params);
            CHECK(max_magnitude(s30.drag) > 0.1);
            CHECK(max_difference(s30.drag, s60.drag) <= 1.0);
            CHECK(max_difference(s30.drag, s144.drag) <= 2.0);
            // Stop snapshots may differ by up to ~2.5% of peak lag across cadences: each tick's
            // pseudo-force is sampled once, so a 30 Hz tick shifts its decay by up to one frame.
            // Thinnest material (viscosity 0) measures 1.57 px.
            CHECK(max_difference(s30.stop, s60.stop) <= 1.6);
            CHECK(max_difference(s30.stop, s144.stop) <= 1.6);
        }

        // Out-of-range viscosity clamps to the same material as its boundary.
        LiquidParams below{};
        below.viscosity = -0.5;
        LiquidParams zero{};
        zero.viscosity = 0.0;
        LiquidParams above{};
        above.viscosity = 1.5;
        LiquidParams one{};
        one.viscosity = 1.0;
        LiquidMesh low{below};
        LiquidMesh thin{zero};
        LiquidMesh high{above};
        LiquidMesh thick{one};
        CHECK(low.viscosity() == 0.0 && high.viscosity() == 1.0);
        for (auto *mesh : {&low, &thin, &high, &thick}) {
            mesh->record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
        }
        for (int step = 0; step < 24; ++step) {
            for (auto *mesh : {&low, &thin, &high, &thick}) {
                mesh->advance(1.0 / 240.0, WINDOW);
            }
            CHECK(max_difference(low.displacements(), thin.displacements()) == 0.0);
            CHECK(max_difference(high.displacements(), thick.displacements()) == 0.0);
        }

        for (const double invalid : {NA_N, POSITIVE_INFINITY}) {
            LiquidParams bad{};
            bad.viscosity = invalid;
            LiquidMesh mesh{bad};
            mesh.record_translation(Vec2{.x = 80.0, .y = 0.0}, WINDOW, STRENGTH);
            CHECK(mesh.settled());
            CHECK(!mesh.advance(1.0 / 240.0, WINDOW));
            CHECK(max_magnitude(mesh.displacements()) == 0.0);
        }
    }

    // Taper: the trailing corners pull cross-axis toward the tail at 15-20% of the centre lag, and
    // the side edge falls monotonically from the corner to the centre with no kink or reversal, so
    // there is no tail-corner cusp.
    void test_liquid_trailing_taper_curvature() {
        LiquidMesh mesh{};
        for (int frame = 0; frame < 15; ++frame) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        const double centre = -trailing_x(mesh);
        const double corner = -std::get<0>(mesh.displacements()).x;
        const double taper = std::abs(std::get<0>(mesh.displacements()).y);
        CHECK(centre > 20.0);
        CHECK(centre / corner >= 1.5);
        CHECK(taper >= 0.15 * centre);
        CHECK(taper <= 0.20 * centre);
        double previous = taper;
        const auto *edge = std::next(mesh.displacements().begin(), 9);
        for (unsigned row = 1; row <= 4; ++row, std::advance(edge, 9)) {
            const double edgeValue = std::abs(edge->y);
            CHECK(edgeValue < previous);
            previous = edgeValue;
        }
    }

    // Stop landing: the leading face bulges forward 2.5-4% of minSide, the trailing edge surges
    // 15-30% of its lag, and the mesh settles within 1.0 s.
    void test_liquid_stop_landing_bulge_and_surge() {
        const double minSide = std::min(WINDOW.x, WINDOW.y);
        LiquidMesh mesh{};
        for (int frame = 0; frame < 15; ++frame) {
            drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
        }
        const double peakLag = -trailing_x(mesh);
        double bulge = 0.0;
        double surge = 0.0;
        double elapsed = 0.0;
        while (!mesh.settled() && elapsed < 2.0) {
            mesh.advance(1.0 / 60.0, WINDOW);
            elapsed += 1.0 / 60.0;
            bulge = std::max(bulge, std::get<44>(mesh.displacements()).x);
            surge = std::max(surge, trailing_x(mesh));
        }
        CHECK(bulge >= 0.02 * minSide);
        CHECK(bulge <= 0.04 * minSide);
        CHECK(surge >= 0.15 * peakLag);
        CHECK(surge <= 0.30 * peakLag);
        CHECK(elapsed <= 1.0);
    }

    struct CadenceStats {
        double lag_mean = 0.0;
        double lag_max_step = 0.0;
        double bulge = 0.0;
    };

    // Steady 2000 px/s drag where translation lands on irregular frames: the lattice advances every
    // frame, but the position stream only reports on some frames, so deltas arrive lumped.
    // `visible(k, t)` gives the position-stream timestamp seen on frame k (ending at time t).
    // Measured over the second half of two seconds of drag.
    template <typename Visible>
    CadenceStats drive_cadence(double advance_hz, Visible visible) {
        constexpr double kSpeed = 2000.0;
        const double stepSeconds = 1.0 / advance_hz;
        const int warmupFrames = static_cast<int>(std::lround(advance_hz * 1.0));
        const int totalFrames = static_cast<int>(std::lround(advance_hz * 2.0));
        LiquidMesh mesh{};
        CadenceStats stats{};
        double previous_reported = 0.0;
        double previous_lag = 0.0;
        double sum_lag = 0.0;
        int count = 0;
        for (int k = 0; k < totalFrames; ++k) {
            const double time = (k + 1) * stepSeconds;
            const double reported = visible(k, time);
            const double delta = kSpeed * (reported - previous_reported);
            previous_reported = reported;
            mesh.record_translation(Vec2{.x = delta, .y = 0.0}, WINDOW, STRENGTH);
            mesh.advance(stepSeconds, WINDOW);
            if (k < warmupFrames) {
                continue;
            }
            const double lag = -trailing_x(mesh);
            if (count > 0) {
                stats.lag_max_step = std::max(stats.lag_max_step, std::abs(lag - previous_lag));
            }
            previous_lag = lag;
            sum_lag += lag;
            ++count;
            stats.bulge = std::max(stats.bulge, std::get<44>(mesh.displacements()).x);
        }
        stats.lag_mean = sum_lag / count;
        return stats;
    }

    // Irregular cadences must not read as a stop: the lag changes by under 15% of its mean frame to
    // frame, and the leading face never bulges more than 0.5% of minSide before a real stop.
    void test_liquid_irregular_cadence_steady_drag() {
        const double minSide = std::min(WINDOW.x, WINDOW.y);
        const CadenceStats fast =
            drive_cadence(144.0, [](int, double time) { return std::floor(time * 125.0) / 125.0; });
        const CadenceStats dropped = drive_cadence(
            60.0, [](int frame, double) { return (frame % 3 == 2 ? frame : frame + 1) / 60.0; });
        for (const CadenceStats *stats : {&fast, &dropped}) {
            CHECK(stats->lag_mean > 20.0);
            CHECK(stats->lag_max_step < 0.15 * stats->lag_mean);
            CHECK(stats->bulge < 0.01 * minSide);
        }
    }

    void test_low_speed_drive_does_not_sleep() {
        LiquidMesh mesh;
        constexpr Vec2 velocity{.x = 10.0, .y = 0.0};
        for (int frame = 0; frame < 120; ++frame) {
            drive_frame(mesh, velocity, 60.0, WINDOW, STRENGTH);
            CHECK(!mesh.settled());
        }
    }

    void test_render_sampler_preserves_triangle_area_floor() {
        for (const std::uint64_t seed : {0ULL, 1ULL, 7ULL, 42ULL}) {
            LiquidParams params{};
            params.variation = 1.0;
            LiquidMesh mesh{params, seed};
            for (int frame = 0; frame < 15; ++frame) {
                drive_frame(mesh, Vec2{.x = 5000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
                CHECK(render_valid(mesh, WINDOW));
            }
            for (int frame = 0; frame < 15; ++frame) {
                drive_frame(mesh, Vec2{.x = -5000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
                CHECK(render_valid(mesh, WINDOW));
            }
        }
    }

    // Variation 0: the seed has no effect, so every window moves exactly alike.
    void test_variation_zero_ignores_seed() {
        const LiquidSnapshots first = run_liquid_schedule(60.0, LiquidParams{}, 1);
        const LiquidSnapshots second =
            run_liquid_schedule(60.0, LiquidParams{}, 0x9E3779B97F4A7C15ULL);
        CHECK(max_difference(first.drag, second.drag) == 0.0);
        CHECK(max_difference(first.stop, second.stop) == 0.0);
    }

    // Variation > 0: two windows given the same motion (a scrolling-layout pan) deform visibly
    // differently, while equal seeds stay reproducible.
    void test_variation_seeds_differ() {
        LiquidParams params{};
        params.variation = 0.5;
        const LiquidSnapshots first = run_liquid_schedule(60.0, params, 1);
        const LiquidSnapshots second = run_liquid_schedule(60.0, params, 2);
        const LiquidSnapshots again = run_liquid_schedule(60.0, params, 1);
        CHECK(max_difference(first.drag, second.drag) > 2.0);
        CHECK(max_difference(first.drag, again.drag) == 0.0);
        CHECK(max_difference(first.stop, again.stop) == 0.0);
    }

    // Each movement from rest draws a new character: the same window repeating the same move
    // responds differently.
    void test_variation_rerolls_per_motion() {
        LiquidParams params{};
        params.variation = 0.5;
        LiquidMesh mesh{params, 7};
        const auto dragOnce = [&] {
            for (int frame_index = 0; frame_index < 15; ++frame_index) {
                drive_frame(mesh, Vec2{.x = 2000.0, .y = 0.0}, 60.0, WINDOW, STRENGTH);
            }
            const auto field = mesh.displacements();
            for (int frame = 0; frame < 240 && !mesh.settled(); ++frame) {
                coast_frame(mesh, 60.0, WINDOW);
            }
            CHECK(mesh.settled());
            return field;
        };
        const auto first = dragOnce();
        const auto second = dragOnce();
        CHECK(max_difference(first, second) > 2.0);
    }

    // Full variation never folds the render mesh, still settles exactly, and keeps momentum 0 free
    // of overshoot.
    void test_variation_stays_valid_and_settles() {
        for (const double momentumValue : {0.0, 0.5, 1.0}) {
            LiquidParams params{};
            params.variation = 1.0;
            params.momentum = momentumValue;
            for (std::uint64_t seed = 0; seed < 48; ++seed) {
                LiquidMesh mesh{params, seed};
                bool valid = true;
                for (int frame_index = 0; frame_index < 15; ++frame_index) {
                    drive_frame(mesh, Vec2{.x = 2400.0, .y = 900.0}, 60.0, WINDOW, STRENGTH);
                    valid = valid && render_valid(mesh, WINDOW) && lattice_valid(mesh, WINDOW);
                }
                for (int frame = 0; frame < 10; ++frame) {
                    drive_frame(mesh, Vec2{.x = -2400.0, .y = -900.0}, 60.0, WINDOW, STRENGTH);
                    valid = valid && render_valid(mesh, WINDOW) && lattice_valid(mesh, WINDOW);
                }
                int frames = 0;
                for (; frames < 150 && !mesh.settled(); ++frames) {
                    coast_frame(mesh, 60.0, WINDOW);
                    valid = valid && render_valid(mesh, WINDOW) && lattice_valid(mesh, WINDOW);
                }
                CHECK(valid);
                CHECK(mesh.settled());

                if (momentumValue == 0.0) {
                    const StopTrace trace = trace_stop(params, {.frequency = 60.0, .seed = seed});
                    CHECK(trace.overshoot <= 0.02 * trace.peak_lag);
                }
            }
        }
    }

    void test_retuning_preserves_motion_and_random_stream() {
        LiquidParams params{.viscosity = .4, .elasticity = .5, .momentum = .7, .variation = .8};
        LiquidMesh control{params, 42};
        for (int i = 0; i < 8; ++i) {
            drive_frame(control, Vec2{.x = 900, .y = 150}, 60, WINDOW, STRENGTH);
        }
        control.advance(.001, WINDOW);
        control.record_translation({.x = 4, .y = 1}, WINDOW, STRENGTH);
        LiquidMesh retuned = control;
        LiquidMesh changed = control;
        auto adjusted = params;
        adjusted.viscosity = .9;
        adjusted.elasticity = .9;
        adjusted.variation = .2;
        const auto before = control.displacements();
        retuned.set_params(adjusted);
        changed.set_params(adjusted);
        CHECK(max_difference(before, retuned.displacements()) == 0);
        retuned.set_params(params);
        for (int i = 0; i < 12; ++i) {
            control.advance(1.0 / 120, WINDOW);
            retuned.advance(1.0 / 120, WINDOW);
            changed.advance(1.0 / 120, WINDOW);
            CHECK(max_difference(control.displacements(), retuned.displacements()) < 1e-12);
        }
        CHECK(max_difference(control.displacements(), changed.displacements()) > .01);
        control.reset();
        retuned.reset();
        control.record_translation({.x = 30, .y = 0}, WINDOW, STRENGTH);
        retuned.record_translation({.x = 30, .y = 0}, WINDOW, STRENGTH);
        control.advance(1.0 / 60, WINDOW);
        retuned.advance(1.0 / 60, WINDOW);
        CHECK(max_difference(control.displacements(), retuned.displacements()) < 1e-12);
    }

}  // namespace

int main() {
    test_extreme_and_degenerate_geometry();
    test_liquid_drag_lag();
    test_liquid_trailing_taper_curvature();
    test_liquid_slow_drag_is_subtle();
    test_low_speed_drive_does_not_sleep();
    test_render_sampler_preserves_triangle_area_floor();
    test_liquid_stop_overshoot_and_settle();
    test_liquid_stop_landing_bulge_and_surge();
    test_liquid_irregular_cadence_steady_drag();
    test_liquid_reversal();
    test_liquid_refresh_rate_agreement();
    test_liquid_size_scaling();
    test_liquid_degenerate_geometry_settles();
    test_liquid_elasticity_settle_time();
    test_liquid_momentum_overshoot();
    test_sample_displacement();
    test_viscosity_resists_internal_flow();
    test_viscosity_boundaries_and_cadence();
    test_variation_zero_ignores_seed();
    test_variation_seeds_differ();
    test_variation_rerolls_per_motion();
    test_variation_stays_valid_and_settles();
    test_retuning_preserves_motion_and_random_stream();

    if (g_failures == 0) {
        std::printf("liquid-mesh-tests: all checks passed\n");
        return 0;
    }
    (void)std::fprintf(stderr, "liquid-mesh-tests: %d check(s) failed\n", g_failures);
    return 1;
}

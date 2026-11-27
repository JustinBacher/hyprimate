// Numerical witness only: this does not implement the Open window worker.
#include "wasm/WasmRuntime.hpp"
#include "window/paper/PaperCrumple.hpp"
#include "window/paper/tests/PaperCrumpleWasiFixture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

namespace {
using namespace hyprimate;
using namespace hyprimate::wasm;
using namespace paper_wasi_fixture;
constexpr std::array<std::string_view, 5> Exports{
    "setup", "prepare_quantum", "finalize", "advance", "topology_trap"};
struct Range { std::uint32_t offset{}, size{}; bool present{}; };
struct Host {
    HyprimateWindowObservationV1 observation{};
    std::array<Range, 3> ranges{};
};
std::int32_t host(void *context, Operation op, std::uint32_t slot, std::uint32_t offset,
                  std::span<std::byte> bytes) {
    auto &h = *static_cast<Host *>(context);
    if (op == Operation::WindowObservation && bytes.size() == sizeof(h.observation)) {
        std::memcpy(bytes.data(), &h.observation, bytes.size());
        return 0;
    }
    if (op == Operation::WindowStageOutput && slot < h.ranges.size() && !h.ranges[slot].present) {
        h.ranges[slot] = {offset, static_cast<std::uint32_t>(bytes.size()), true};
        return 0;
    }
    return -1;
}
std::expected<void, std::string> copy_range(void *context, std::span<const std::byte> bytes) {
    std::memcpy(context, bytes.data(), bytes.size());
    return {};
}
bool borrow(Instance &instance, Range range, void *destination, std::size_t size) {
    if (!range.present || range.size != size) return false;
    if (!size) return true;
    const auto result = instance.with_read_range(range.offset, range.size, copy_range, destination);
    if (!result) std::cerr << "staged range: " << result.error() << '\n';
    return result.has_value();
}
enum class Invocation { Success, FuelBoundary, Failure };
std::expected<void, std::string> mark_read(void *context, std::span<const std::byte>) {
    *static_cast<bool *>(context) = true;
    return {};
}
Invocation invoke(Instance &instance, Host &h, std::size_t entry, Header &header,
                  std::vector<Point> &points, std::vector<Face> &faces, ExecutionStatistics &stats) {
    const auto previous = h.ranges;
    h.ranges = {};
    header = {};
    points.clear();
    faces.clear();
    const auto tick = instance.begin_tick();
    if (!tick) { std::cerr << "begin_tick: " << tick.error() << '\n'; return Invocation::Failure; }
    const auto result = instance.run_window(entry, host, &h, &stats);
    if (!result) {
        // A fuel trap is an expected boundary only for one packing quantum.
        // Neither a previously staged range nor one offered before the trap may
        // be borrowed after a failed invocation, even if a callback saw it.
        bool read_called = false;
        bool rejected = !instance.with_read_range(0, 0, mark_read, &read_called);
        for (const auto &ranges : {previous, h.ranges}) {
            for (const auto &range : ranges) {
                if (range.present && instance.with_read_range(range.offset, range.size, mark_read, &read_called))
                    rejected = false;
            }
        }
        const bool fuel = result.error().find("fuel") != std::string::npos ||
                          result.error().find("Fuel") != std::string::npos;
        if (entry == 1 && fuel && rejected && !read_called)
            return Invocation::FuelBoundary;
        std::cerr << Exports[entry] << ": " << result.error()
                  << " (staged ranges rejected=" << (rejected && !read_called) << ")\n";
        return Invocation::Failure;
    }
    if (!borrow(instance, h.ranges[Metadata], &header, sizeof(header)) ||
        header.points > MaxPoints || header.faces > MaxFaces) return Invocation::Failure;
    points.resize(header.points); faces.resize(header.faces);
    if (header.state == Pending)
        return !header.points && !header.faces && !h.ranges[Points].present && !h.ranges[Faces].present
                   ? Invocation::Success : Invocation::Failure;
    return borrow(instance, h.ranges[Points], points.data(), points.size() * sizeof(Point)) &&
           borrow(instance, h.ranges[Faces], faces.data(), faces.size() * sizeof(Face))
               ? Invocation::Success : Invocation::Failure;
}
bool compare_pending(const Header &h, const PaperCrumple &native, unsigned remaining) {
    PaperSurface surface;
    native.frame(surface);
    return native.pending_open_steps() == remaining && !native.active() && !native.closed() &&
           surface.points.empty() && surface.faces.empty() && surface.opacity == 0 &&
           h.state == Pending && h.remaining == remaining && !h.points && !h.faces &&
           h.size[0] == surface.size.x && h.size[1] == surface.size.y &&
           h.opacity == surface.opacity && h.shading == surface.shading &&
           h.thickness == surface.thickness && h.shadow_strength == surface.shadow_strength &&
           h.interaction_mesh == surface.interaction_mesh;
}
bool close(double a, double b, double tolerance = 2e-4) {
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tolerance;
}
bool compare(const Header &h, const std::vector<Point> &points, const std::vector<Face> &faces,
             const PaperCrumple &native, double &max_error, double &max_fold) {
    PaperSurface surface;
    native.frame(surface);
    if (h.state != (native.active() ? Pose : Complete) || h.remaining ||
        points.size() != surface.points.size() || faces.size() != surface.faces.size() ||
        !close(h.size[0], surface.size.x) || !close(h.size[1], surface.size.y) ||
        !close(h.opacity, surface.opacity) || !close(h.shading, surface.shading) ||
        !close(h.thickness, surface.thickness) || !close(h.shadow_strength, surface.shadow_strength) ||
        h.interaction_mesh != surface.interaction_mesh) return false;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto &a = points[i]; const auto &b = surface.points[i];
        const std::array lhs{a.x, a.y, a.z, a.u, a.v};
        const std::array rhs{b.position.x, b.position.y, b.position.z, b.uv.x, b.uv.y};
        for (std::size_t k = 0; k < lhs.size(); ++k) {
            if (!close(lhs[k], rhs[k])) return false;
            max_error = std::max(max_error, std::abs(lhs[k] - rhs[k]));
        }
        max_fold = std::max(max_fold, std::abs(a.z));
        if (a.contact != b.contact || a.reserved) return false;
    }
    for (std::size_t i = 0; i < faces.size(); ++i)
        for (unsigned k = 0; k < 3; ++k)
            if (faces[i].vertex[k] != surface.faces[i].vertex[k] ||
                !close(faces[i].crease[k], surface.faces[i].crease[k])) return false;
    return true;
}
bool replay(const Module &module, unsigned scenario) {
    Instance instance;
    auto init = instance.initialize(module);
    if (!init) { std::cerr << "initialize: " << init.error() << '\n'; return false; }
    Host h;
    auto &o = h.observation;
    o.event_seed = UINT64_C(0xfedcba9876543210) + scenario;
    o.requested_duration_s = 0.6;
    o.edge = scenario;
    o.capture[0] = 83; o.capture[1] = 119; o.capture[2] = scenario ? 960 : 640; o.capture[3] = 480;
    o.pointer[0] = o.capture[0] + o.capture[2] * 0.17;
    o.pointer[1] = o.capture[1] + o.capture[3] * 0.81;
    o.flags = HYPRIMATE_WINDOW_POINTER_VALID;
    Header header{};
    std::vector<Point> points;
    std::vector<Face> faces;
    ExecutionStatistics stats{};
    const char *label = scenario ? "folded" : "sparse";
    PaperCrumple native;
    const auto setup_both = [&] {
        if (!native.setup_open(params(o), o.event_seed, {o.capture[2], o.capture[3]}, cursor(o)))
            return false;
        return invoke(instance, h, 0, header, points, faces, stats) == Invocation::Success &&
               compare_pending(header, native, 56) && points.empty() && faces.empty();
    };
    // A second setup restarts an unpublished in-flight model with identical input.
    if (!setup_both() || !setup_both()) {
        std::cerr << label << ": setup/restart mismatch\n";
        return false;
    }
    unsigned completed = 0;
    bool restarted_after_step = false;
    while (*native.pending_open_steps() > 0) {
        const unsigned before = *native.pending_open_steps();
        const unsigned step_number = 57 - before;
        const auto outcome = invoke(instance, h, 1, header, points, faces, stats);
        if (outcome == Invocation::FuelBoundary) {
            std::cout << label << ": prep step " << step_number
                      << " exhausted the " << FuelPerTick
                      << " fuel synchronous lifecycle budget; " << completed
                      << " quanta completed, no packet accepted and staged ranges revoked"
                      << " (not a measurement of the worker ceiling "
                      << MaxWorkerFuelPerQuantum << ")\n";
            return points.empty() && faces.empty();
        }
        if (outcome != Invocation::Success) {
            std::cerr << label << ": preparation failed at step " << step_number << '\n';
            return false;
        }
        native.resume_open(PrepStepsPerCall);
        ++completed;
        if (!compare_pending(header, native, before - PrepStepsPerCall)) {
            std::cerr << label << ": pending mismatch at step " << step_number << '\n';
            return false;
        }
        // If a quantum fits, also restart after real partial work rather than
        // only testing a repeated setup. Never expose that partial state.
        if (!restarted_after_step) {
            restarted_after_step = true;
            if (!setup_both()) {
                std::cerr << label << ": restart after preparation failed\n";
                return false;
            }
        }
    }
    if (!native.finalize_open()) return false;
    double max_error = 0, max_fold = 0;
    if (invoke(instance, h, 2, header, points, faces, stats) != Invocation::Success ||
        !compare(header, points, faces, native, max_error, max_fold) || header.opacity != 0) return false;
    bool visible = false;
    o.delta_s = 1.0 / 240;
    for (unsigned i = 0; i < 80 && native.active(); ++i) {
        if (invoke(instance, h, 3, header, points, faces, stats) != Invocation::Success) return false;
        native.advance(o.delta_s);
        if (!compare(header, points, faces, native, max_error, max_fold)) {
            std::cerr << "pose mismatch at advance " << i << '\n'; return false;
        }
        visible |= header.opacity > 0;
    }
    std::cout << (scenario ? "folded" : "sparse") << ": visible=" << visible
              << " max_z=" << max_fold << " max_error=" << max_error
              << " calls=" << stats.entry_calls << " transferred=" << stats.transfer_bytes << '\n';
    return visible && max_fold > 1e-4;
}
bool topology_traps(const Module &module) {
    for (unsigned kind = 0; kind < 4; ++kind) {
        Instance instance;
        if (!instance.initialize(module) || !instance.begin_tick()) return false;
        Host h;
        h.observation.edge = kind;
        const auto result = instance.run_window(4, host, &h);
        if (result || result.error().find("unreachable") == std::string::npos ||
            h.ranges[Metadata].present) {
            std::cerr << "topology failure did not trap for case " << kind << '\n';
            return false;
        }
    }
    return true;
}
}
int main(int argc, char **argv) {
    if (argc != 2) { std::cerr << "usage: paper-crumple-wasi-replay model.wasm\n"; return 2; }
    for (const char *name : {"CURVE", "HEADROOM", "DWELL", "PRESS_START", "LEAD"})
        if (std::getenv(name)) { std::cerr << "unset native tuning " << name << " for replay\n"; return 2; }
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<char> raw{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    if (raw.empty()) { std::cerr << "cannot read reactor\n"; return 2; }
    Module module;
    auto prepared = module.prepare(std::as_bytes(std::span(raw)), Exports, ImportProfile::WindowLifecycleV1);
    if (!prepared) { std::cerr << "strict admission: " << prepared.error() << '\n'; return 1; }
    const bool sparse = replay(module, 0);
    const bool folded = replay(module, 1);
    const bool traps = topology_traps(module);
    return sparse && folded && traps ? 0 : 1;
}

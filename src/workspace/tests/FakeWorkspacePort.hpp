#pragma once

#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "FakeWorkspaceCapture.hpp"
#include "workspace/WorkspaceCapturePolicy.hpp"
#include "workspace/WorkspaceIdentity.hpp"
#include "workspace/WorkspaceTurn.hpp"

namespace hyprimate::workspace::test {

    struct FakeWorkspace {
        int number;
    };

    struct FakeWorkspacePort {
        using Workspace = std::weak_ptr<FakeWorkspace>;
        using Composition = TurnComposition<Workspace>;
        struct Preview {
            JourneyEndpoint endpoint;
            std::shared_ptr<int> image;
            std::shared_ptr<int> previous_image;
            float live_mix = 1.F;
        };
        struct Capture {
            CaptureKind kind;
            Composition composition;
        };
        struct Wallpaper {
            int texture = 0;
            int generation = 0;
            bool operator==(const Wallpaper &) const = default;
        };
        struct Slot {
            std::int64_t identity = 0;
            Wallpaper wallpaper;
        };
        struct PresentationPort {
            std::vector<FloatingFacts> old;
            std::vector<FloatingFacts> live;
            std::vector<FloatingPresentation> emitted;
            bool allocation_succeeds = true;
            [[nodiscard]] std::size_t old_count() const {
                return old.size();
            }
            [[nodiscard]] std::size_t live_count() const {
                return live.size();
            }
            [[nodiscard]] FloatingFacts old_window(std::size_t index) const {
                return old[index];
            }
            [[nodiscard]] FloatingFacts live_window(std::size_t index) const {
                return live[index];
            }
            void begin(std::size_t count) {
                if (!allocation_succeeds) {
                    throw std::bad_alloc();
                }
                emitted.clear();
                emitted.reserve(count);
            }
            void emit(const FloatingPresentation &command) {
                emitted.push_back(command);
            }
        };

        Composition composition(const std::shared_ptr<FakeWorkspace> &normal,
            const std::shared_ptr<FakeWorkspace> &special = {}) {
            return {.identity = identities.get(normal, special),
                .workspace = special ? special : normal,
                .numbered = normal ? std::optional<std::uint32_t>(normal->number) : std::nullopt,
                .special = static_cast<bool>(special)};
        }
        bool buffers(bool active) {
            buffer_checks.push_back(active);
            auto facts = capture_buffer_facts;
            facts.native_ready = facts.native_ready && buffers_ready;
            facts.active = active;
            facts.scene_safe = scene_safe();
            facts.hud_safe = hud_safe();
            const auto featuresValue = capture_scene.enabled ? capture_scene.features
                                                             : CaptureFeatures{.layered = layered(),
                                                                   .native_hud = native_hud()};
            buffer_action = capture_buffer_plan(facts, featuresValue);
            if (buffer_action == CaptureBufferAction::Allocate && buffer_allocation_succeeds) {
                ++buffer_allocations;
                capture_buffer_facts.base.fill(true);
                capture_buffer_facts.planes.fill(true);
                facts.base = capture_buffer_facts.base;
                facts.planes = capture_buffer_facts.planes;
            }
            return capture_buffer_plan(facts, featuresValue) == CaptureBufferAction::Reuse;
        }
        double duration(
            const JourneyEndpoint &from, const JourneyEndpoint &destination, double base) {
            timed_pair = {from.identity, destination.identity};
            return base;
        }
        std::optional<std::pair<double, Transition::Curve>> next_pair_timing;
        [[nodiscard]] const auto &next_pair(
            const JourneyEndpoint &, const JourneyEndpoint &) const {
            return next_pair_timing;
        }
        [[nodiscard]] WorkspaceTravel travel() const {
            return path_measure;
        }
        WorkspaceTravel path_measure = nullptr;
        [[nodiscard]] double live_boundary() const {
            return boundary;
        }
        [[nodiscard]] bool reuse_captures() const {
            return snapshot_endpoints;
        }
        double frame_gap = STALL_SECONDS;
        [[nodiscard]] double max_frame_gap() const {
            return frame_gap;
        }
        [[nodiscard]] bool layered() const {
            return layered_capture;
        }
        [[nodiscard]] bool native_hud() const {
            return hud_enabled;
        }
        [[nodiscard]] double now() const {
            return time;
        }
        [[nodiscard]] bool scene_safe() const {
            return capture_scene_safe(safety_facts);
        }
        [[nodiscard]] bool hud_safe() const {
            return capture_hud_safe(retiring_shell);
        }
        [[nodiscard]] InactiveSourceFacts inactive_source_facts(
            const Composition & /*unused*/) const {
            return inactive_facts;
        }
        bool clone_capture(CaptureKind kind) {
            clones.push_back(kind);
            return clone_succeeds;
        }
        void release_blend(CaptureKind kind) {
            releases.push_back(kind);
        }
        bool capture_inactive_source(const Composition &value) {
            inactive_source = value.identity;
            return inactive_capture_succeeds && (!capture_scene.enabled || capture_scene.run());
        }
        bool capture(CaptureKind kind, const Composition &value) {
            captures.push_back({.kind = kind, .composition = value});
            if (!capture_succeeds || (capture_scene.enabled && !capture_scene.run())) {
                return false;
            }
            auto &slot = kind == CaptureKind::SourceIsolated ? source : destination;
            slot.identity = value.identity;
            slot.wallpaper = next_wallpaper;
            return true;
        }
        void swap_slots() {
            std::swap(source, destination);
            ++swaps;
        }
        void damage() {
            ++damages;
        }
        void diagnostic(std::string_view reason) {
            diagnostics.push_back(reason);
        }
        void landed() {
            ++landings;
        }
        void advance(double seconds) {
            time += seconds;
        }

        CompositionIdentities<std::shared_ptr<FakeWorkspace>, Workspace> identities;
        FakeWorkspaceCapture capture_scene;
        CaptureSafetyFacts safety_facts;
        bool retiring_shell = false;
        CaptureBufferFacts capture_buffer_facts{.native_ready = true,
            .scene_safe = true,
            .base = {true, true, true, true, true, true},
            .planes = {true, true, true, true, true, true}};
        CaptureBufferAction buffer_action = CaptureBufferAction::Reuse;
        bool buffer_allocation_succeeds = true;
        int buffer_allocations = 0;
        std::vector<Capture> captures;
        std::vector<bool> buffer_checks;
        std::vector<CaptureKind> clones;
        std::vector<CaptureKind> releases;
        InactiveSourceFacts inactive_facts;
        bool layered_capture = true;
        bool hud_enabled = false;
        bool clone_succeeds = true;
        bool inactive_capture_succeeds = true;
        Slot source;
        Slot destination;
        Wallpaper next_wallpaper;
        std::pair<std::int64_t, std::int64_t> timed_pair;
        double boundary = 1.0;
        bool snapshot_endpoints = false;
        std::int64_t inactive_source = 0;
        bool buffers_ready = true;
        bool capture_succeeds = true;
        int swaps = 0;
        int damages = 0;
        std::vector<std::string_view> diagnostics;
        int landings = 0;
        double time = 0.0;
    };

    struct RecordingWorkspaceStyle {
        struct Draw {
            double progress;
            Direction direction;
            bool matching_wallpaper;
            double live_value;
        };
        bool draw(double progress, Direction direction, bool matching_wallpaper) {
            draws.push_back({.progress = progress,
                .direction = direction,
                .matching_wallpaper = matching_wallpaper,
                .live_value = live_value});
            return succeeds;
        }
        std::vector<Draw> draws;
        double live_value = 0.0;
        bool succeeds = true;
    };

    // Bridges the recording fake port to the compiled core's typed port.
    // Associations are minted here and resolved back to fake workspaces only
    // inside this adapter; the core only echoes the opaque tokens.
    struct FakeWorkspaceTurnPort : FakeWorkspacePort, IWorkspaceTurnPort {
        using Composition = TurnComposition<WorkspaceAssociation>;

        Composition composition(const std::shared_ptr<FakeWorkspace> &normal,
            const std::shared_ptr<FakeWorkspace> &special = {}) {
            const auto fake = FakeWorkspacePort::composition(normal, special);
            return {.identity = fake.identity,
                .workspace = association_for(special ? special : normal),
                .numbered = fake.numbered,
                .special = fake.special,
                .logical_order = fake.logical_order,
                .placement = fake.placement,
                .owner = fake.owner,
                .monitor_x = fake.monitor_x,
                .monitor_y = fake.monitor_y,
                .monitor_width = fake.monitor_width,
                .monitor_height = fake.monitor_height};
        }
        [[nodiscard]] FakeWorkspacePort::Composition to_fake(const Composition &composition) const {
            FakeWorkspacePort::Composition fake;
            fake.identity = composition.identity;
            for (const auto &[association, workspace] : m_workspaces) {
                if (association == composition.workspace) {
                    fake.workspace = workspace;
                    break;
                }
            }
            fake.numbered = composition.numbered;
            fake.special = composition.special;
            fake.logical_order = composition.logical_order;
            fake.placement = composition.placement;
            fake.owner = composition.owner;
            fake.monitor_x = composition.monitor_x;
            fake.monitor_y = composition.monitor_y;
            fake.monitor_width = composition.monitor_width;
            fake.monitor_height = composition.monitor_height;
            return fake;
        }
        bool buffers(bool active) override {
            return FakeWorkspacePort::buffers(active);
        }
        double duration(
            const JourneyEndpoint &from, const JourneyEndpoint &destination, double base) override {
            return FakeWorkspacePort::duration(from, destination, base);
        }
        std::optional<std::pair<double, Transition::Curve>> next_pair(
            const JourneyEndpoint &, const JourneyEndpoint &) override {
            return next_pair_timing;
        }
        [[nodiscard]] WorkspaceTravel travel() const override {
            return FakeWorkspacePort::travel();
        }
        [[nodiscard]] double live_boundary() const override {
            return FakeWorkspacePort::live_boundary();
        }
        [[nodiscard]] bool reuse_captures() const override {
            return FakeWorkspacePort::reuse_captures();
        }
        [[nodiscard]] double max_frame_gap() const override {
            return FakeWorkspacePort::max_frame_gap();
        }
        [[nodiscard]] bool layered() const override {
            return FakeWorkspacePort::layered();
        }
        [[nodiscard]] bool native_hud() const override {
            return FakeWorkspacePort::native_hud();
        }
        [[nodiscard]] double now() const override {
            return FakeWorkspacePort::now();
        }
        bool scene_safe() override {
            return FakeWorkspacePort::scene_safe();
        }
        bool hud_safe() override {
            return FakeWorkspacePort::hud_safe();
        }
        InactiveSourceFacts inactive_source_facts(const Composition &composition) override {
            return FakeWorkspacePort::inactive_source_facts(to_fake(composition));
        }
        bool clone_capture(CaptureKind kind) override {
            return FakeWorkspacePort::clone_capture(kind);
        }
        void release_blend(CaptureKind kind) override {
            FakeWorkspacePort::release_blend(kind);
        }
        bool capture_inactive_source(const Composition &composition) override {
            return FakeWorkspacePort::capture_inactive_source(to_fake(composition));
        }
        bool capture(CaptureKind kind, const Composition &composition) override {
            return FakeWorkspacePort::capture(kind, to_fake(composition));
        }
        void swap_slots() override {
            FakeWorkspacePort::swap_slots();
        }
        void damage() override {
            FakeWorkspacePort::damage();
        }
        void diagnostic(std::string_view reason) override {
            FakeWorkspacePort::diagnostic(reason);
        }
        void landed() override {
            FakeWorkspacePort::landed();
        }

      private:
        WorkspaceAssociation association_for(const std::shared_ptr<FakeWorkspace> &workspace) {
            if (!workspace) {
                return {};
            }
            std::erase_if(m_workspaces, [](const auto &entry) { return entry.second.expired(); });
            for (const auto &[association, held] : m_workspaces) {
                if (held.lock() == workspace) return association;
            }
            const auto association = WorkspaceAssociation{++m_next_association};
            m_workspaces.emplace_back(association, workspace);
            return association;
        }
        std::vector<std::pair<WorkspaceAssociation, std::weak_ptr<FakeWorkspace>>> m_workspaces;
        std::uint64_t m_next_association = 0;
    };

}  // namespace hyprimate::workspace::test

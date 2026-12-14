#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "workspace/WorkspaceIdentity.hpp"
#include "workspace/WorkspaceJourney.hpp"

namespace hyprimate::workspace {

    // Opaque, compositor-agnostic association to a workspace. The workspace core
    // only stores and passes this token back to the owning port; the port (the
    // compositor bridge) mints tokens and resolves them to its own workspace
    // objects. A token carries no lifetime: resolving a stale token is the
    // port's problem, and the core never dereferences it.
    struct WorkspaceAssociation {
        std::uint64_t value = 0;
        bool operator==(const WorkspaceAssociation &) const = default;
        auto operator<=>(const WorkspaceAssociation &) const = default;
    };

    template <class Workspace, class Monitor, class Signature>
    struct WallpaperObservation {
        Workspace workspace;
        Monitor monitor;
        Signature signature;
    };

    // Only wallpaper thumbnails survive turns. Client pixels live in the turn inventory.
    template <class Workspace, class Monitor, class Image, class Signature>
    class WallpaperHistory {
        struct Entry {
            Workspace workspace;
            Monitor monitor;
            Image image;
            Signature signature;
        };

      public:
        template <class Copy>
        void remember(
            Workspace workspace, Monitor monitor, const Signature &signature, Copy &&copy) {
            std::erase_if(m_entries, [](const auto &entry) {
                return entry.workspace.expired() || entry.monitor.expired();
            });
            const auto FOUND = std::ranges::find_if(m_entries,
                [&](const auto &entry) { return entry.workspace.lock() == workspace.lock(); });
            Image image{};
            if (FOUND != m_entries.end()) {
                if (FOUND->signature.allocation == signature.allocation) {
                    image = std::move(FOUND->image);
                }
                m_entries.erase(FOUND);
            } else if (m_entries.size() >= 64) {
                m_entries.erase(m_entries.begin());
            }
            image = std::forward<Copy>(copy)(std::move(image));
            if (image) {
                m_entries.push_back(
                    {std::move(workspace), std::move(monitor), std::move(image), signature});
            }
        }
        [[nodiscard]] Image find(
            const Workspace &workspace, const Monitor &monitor, const Signature &signature) const {
            const auto FOUND = std::ranges::find_if(m_entries, [&](const auto &entry) {
                return entry.workspace.lock() == workspace.lock() &&
                       entry.monitor.lock() == monitor.lock() && entry.signature == signature;
            });
            return FOUND == m_entries.end() ? Image{} : FOUND->image;
        }
        void remove_monitor(const Monitor &monitor) {
            std::erase_if(m_entries, [&](const auto &entry) {
                return entry.monitor.expired() || entry.monitor.lock() == monitor.lock();
            });
        }
        void clear() {
            m_entries.clear();
        }

      private:
        std::vector<Entry> m_entries;
    };

    // One inventoried workspace as seen by the inventory core. `workspace` is the
    // opaque association the inventory port mints; `wallpaper` is an opaque image
    // handle (a type-erased shared pointer owned by the compositor bridge).
    struct InventoryWorkspaceFact {
        WorkspaceAssociation workspace;
        JourneyEndpoint endpoint;
        std::string name;
        std::shared_ptr<void> wallpaper;
        bool owner_ready = false;
        bool local = false;
        bool has_windows = false;
        bool has_retiring = false;
    };

    // Published neighbour preview record. Images are opaque handles owned by the
    // compositor bridge; the inventory core only stores, moves and resets them.
    struct InventoryPreview {
        JourneyEndpoint endpoint;
        std::shared_ptr<void> image;
        std::shared_ptr<void> previous_image;
        float live_mix = 1.F;
    };

    struct PreviewCaptureFacts {
        bool ready = false;
        bool local = false;
        double pixels = 0.0;
    };

    struct PreviewCapturePlan {
        int side = 0;
        bool remote = false;
        bool native_background = false;
    };

    // Narrow port between the (compiled) inventory core and a compositor.
    // Every workspace crosses this boundary as a WorkspaceAssociation and every
    // image as an opaque std::shared_ptr<void> handle.
    class IWorkspaceInventoryPort {
      public:
        virtual ~IWorkspaceInventoryPort() = default;
        IWorkspaceInventoryPort(const IWorkspaceInventoryPort &) = delete;
        IWorkspaceInventoryPort &operator=(const IWorkspaceInventoryPort &) = delete;

        [[nodiscard]] virtual bool owns(
            WorkspaceAssociation workspace, std::uint64_t owner) const = 0;
        [[nodiscard]] virtual bool allowed() const = 0;
        [[nodiscard]] virtual std::uint64_t revision() const = 0;
        [[nodiscard]] virtual double now() const = 0;
        [[nodiscard]] virtual std::size_t workspace_count() const = 0;
        [[nodiscard]] virtual std::vector<InventoryWorkspaceFact> workspaces() const = 0;
        [[nodiscard]] virtual bool includes(const JourneyEndpoint &candidate,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination) const = 0;
        [[nodiscard]] virtual PreviewCaptureFacts capture_facts(
            WorkspaceAssociation workspace) const = 0;
        [[nodiscard]] virtual CompositionPlacements &placements() const = 0;
        [[nodiscard]] virtual std::shared_ptr<void> local_wallpaper(int side) const = 0;
        [[nodiscard]] virtual std::shared_ptr<void> capture(WorkspaceAssociation workspace,
            const std::shared_ptr<void> &wallpaper,
            PreviewCapturePlan plan) const = 0;
        virtual void publish(std::shared_ptr<std::vector<InventoryPreview>> previews) const = 0;

      protected:
        IWorkspaceInventoryPort() = default;
    };

    class WorkspaceInventory {
        struct Job {
            WorkspaceAssociation workspace;
            std::size_t index = 0;
            double priority = 0.0;
            std::shared_ptr<void> wallpaper;
            double started = 0.0;
        };
        struct Ownership {
            WorkspaceAssociation workspace;
            std::uint64_t owner = 0;
        };

      public:
        WorkspaceInventory() = default;
        WorkspaceInventory(const WorkspaceInventory &) = delete;
        WorkspaceInventory &operator=(const WorkspaceInventory &) = delete;

        void prepare(IWorkspaceInventoryPort &port,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination);
        [[nodiscard]] bool current(std::uint64_t revision,
            std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const;
        [[nodiscard]] int thumbnail_side() const {
            return m_side;
        }

      private:
        [[nodiscard]] bool owners_current(
            std::function_ref<bool(WorkspaceAssociation, std::uint64_t)> owns) const;
        static double priority(const JourneyEndpoint &candidate,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination);
        void index(IWorkspaceInventoryPort &port,
            const JourneyEndpoint &source,
            const JourneyEndpoint &destination);
        void blend(double now);

        std::shared_ptr<std::vector<InventoryPreview>> m_previews;
        std::vector<Job> m_jobs;
        std::vector<Ownership> m_owners;
        std::size_t m_next = 0;
        std::size_t m_blending = 0;
        int m_side = 0;
        std::int64_t m_source = 0;
        std::int64_t m_destination = 0;
        std::uint64_t m_revision = 0;
    };
}  // namespace hyprimate::workspace

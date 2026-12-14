#pragma once

#include <array>
#include <cstdint>

#include "window/paper/PaperInteractionHandoff.hpp"

namespace hyprimate {
    class PaperInteractionCheckpoints {
      public:
        struct Checkpoint {
            std::uint64_t serial = 0;
            PaperInteraction::Snapshot interaction{};
            paper_interaction_handoff::V3Buffer handoff{};
        };

        [[nodiscard]] const Checkpoint *find(std::uint64_t serial) const {
            for (const auto &entry : m_entries)
                if (entry.serial == serial) return &entry;
            return nullptr;
        }

        void discard_before(std::uint64_t retain_from) {
            if (!retain_from) return;
            for (auto &entry : m_entries)
                if (entry.serial < retain_from) entry.serial = 0;
        }

        // Published serials increase. Without a fence, reuse the oldest slot;
        // with a fence, leave protected checkpoints available for exact rollback.
        void record(std::uint64_t serial,
            std::uint64_t retain_from,
            const PaperInteraction &interaction,
            const paper_interaction_handoff::V3Buffer &handoff) {
            auto *slot = &m_entries.front();
            for (auto &entry : m_entries) {
                if (entry.serial == serial) {
                    slot = &entry;
                    break;
                }
                if (entry.serial < slot->serial) slot = &entry;
            }
            if (retain_from && slot->serial >= retain_from && slot->serial != serial) return;
            slot->serial = serial;
            slot->interaction = interaction.snapshot();
            slot->handoff = handoff;
        }

      private:
        std::array<Checkpoint, 8> m_entries{};
    };
}  // namespace hyprimate

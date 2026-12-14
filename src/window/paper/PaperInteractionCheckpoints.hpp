#pragma once

#include <cstdint>

#include "shared/CheckpointRing.hpp"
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
            return m_ring.find(serial);
        }

        void discard_before(std::uint64_t retain_from) {
            m_ring.discard_before(retain_from);
        }

        // Published serials increase. Without a fence, reuse the oldest slot;
        // with a fence, leave protected checkpoints available for exact rollback.
        void record(std::uint64_t serial,
            std::uint64_t retain_from,
            const PaperInteraction &interaction,
            const paper_interaction_handoff::V3Buffer &handoff) {
            m_ring.record(serial, retain_from, [&](Checkpoint &entry) {
                entry.serial = serial;
                entry.interaction = interaction.snapshot();
                entry.handoff = handoff;
            });
        }

      private:
        CheckpointRing<Checkpoint, 8> m_ring;
    };
}  // namespace hyprimate

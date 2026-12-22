// Screen-layer authoring SDK (header-only C++, freestanding-friendly).
//
// A screen layer is state that outlives the window that produced it: wakes, deposits, afterimages.
// The window-side guest emits typed records; a screen-side guest simulates them independently on
// the monitor's clock and returns bounded draws. This header hides the wire protocol on both
// sides (receipt queue, availability policy, producer tokens, notice ordering, placement,
// footprint, vertex prefix upload), so an author writes only the effect:
//
//   window side  Emitter<Record, MaxPerTick>   poll() / ready() / add() / flush()
//   screen side  Layer<Policy>                 policy supplies create / advance / done / present
//
// The host owns placement, clipping, lifetime and retirement. See docs/screen-layers.md.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <type_traits>

#include "hyprimate_continuation_v1.h"
#if defined(__wasm32__)
#include "hyprimate_wasm_v1.h"
#endif

namespace hyprimate::screen {

// The wire imports exist in a guest. A native test host that declares and defines them itself
// defines HYPRIMATE_SCREEN_LAYER_IMPORTS_DECLARED to compile the window-side Emitter.
#if defined(__wasm32__) || defined(HYPRIMATE_SCREEN_LAYER_IMPORTS_DECLARED)
    // ---------------------------------------------------------------------------------------------
    // Window side
    // ---------------------------------------------------------------------------------------------

    // Stages records for one screen layer (declaration index `Declaration`) from a Project pass.
    //
    // Emission is optional decoration of the body animation: when the host cannot take a sample
    // this tick the records are dropped, never queued for a later tick or published under another
    // owner, and the body keeps rendering. Only a protocol fault is an error.
    template <typename Record, std::size_t MaxPerTick, std::uint32_t Declaration = 0>
    class Emitter {
        static_assert(std::is_trivially_copyable_v<Record>);
        static_assert(MaxPerTick > 0);

      public:
        // First call of every Project tick: retires terminal receipts in order. False is a protocol
        // fault.
        bool poll() {
            for (;;) {
                HyprimateContinuationPublicationV2 receipt{};
                if (hyprimate_continuation_publication_result_v4(Declaration, &receipt) ||
                    receipt.reserved)
                    return false;
                if (!receipt.id) return receipt.result == HyprimateContinuationPublicationPending;
                if (!pending_count || receipt.id != m_pending_value2[pending_head] ||
                    receipt.result < HyprimateContinuationPublicationAccepted ||
                    receipt.result > HyprimateContinuationPublicationRevoked ||
                    hyprimate_continuation_acknowledge_v4(Declaration, &receipt.id))
                    return false;
                pending_head = (pending_head + 1) % m_pending_value2.size();
                --pending_count;
            }
        }
        // True once this tick's records were staged; a repeated Project of the same tick has
        // nothing to do.
        bool staged(std::uint64_t tick) const {
            return tick == m_last_tick;
        }
        // True when the host can take a sample for this tick. `blocked` is the author's own extra
        // condition (for example a workspace in motion); false means drop this tick's records.
        bool ready(bool blocked = false) const {
            return !blocked && pending_count != m_pending_value2.size() &&
                   hyprimate_continuation_can_stage(Declaration);
        }
        // Global logical coordinates of the capture centre, for records stored in global
        // coordinates.
        bool capture_centre(double &x, double &y) const {
            HyprimateContinuationObserveGeometryV1 geometry{};
            if (hyprimate_continuation_observe_geometry(&geometry)) return false;
            x = geometry.capture[0] + geometry.capture[2] * .5;
            y = geometry.capture[1] + geometry.capture[3] * .5;
            return std::isfinite(x) && std::isfinite(y);
        }
        // Appends one zeroed record, or null when the tick is full.
        Record *add() {
            if (m_count_value2 == MaxPerTick) return nullptr;
            m_batch_value2.records[m_count_value2] = {};
            return &m_batch_value2.records[m_count_value2++];
        }
        std::size_t count() const {
            return m_count_value2;
        }
        // Discards the records added this tick.
        void drop() {
            m_count_value2 = 0;
        }
        // Stages the added records as one batch and clears them. False is a protocol fault.
        bool flush(std::uint64_t tick) {
            if (!m_count_value2) return true;
            if (!m_next_id || pending_count == m_pending_value2.size()) return false;
            m_batch_value2.header.id = m_next_id++;
            m_batch_value2.header.source_token = 0;
            m_last_tick = tick;
            const auto n = m_count_value2;
            m_count_value2 = 0;
            if (hyprimate_continuation_stage_records_v4(
                    Declaration, &m_batch_value2.header, static_cast<std::uint32_t>(n)))
                return false;
            m_pending_value2[(pending_head + pending_count++) % m_pending_value2.size()] =
                m_batch_value2.header.id;
            return true;
        }

      private:
        struct Batch {
            HyprimateContinuationBatchV3 header{};
            std::array<Record, MaxPerTick> records{};
        };
        static_assert(offsetof(Batch, records) == sizeof(HyprimateContinuationBatchV3),
            "records must immediately follow the batch header");
        Batch m_batch_value2{};
        std::size_t m_count_value2 = 0;
        std::uint64_t m_next_id = 1, m_last_tick = 0;
        std::array<std::uint64_t, HYPRIMATE_CONTINUATION_MAX_OUTSTANDING> m_pending_value2{};
        std::size_t pending_head = 0, pending_count = 0;
    };

#endif

    // ---------------------------------------------------------------------------------------------
    // Screen side
    // ---------------------------------------------------------------------------------------------

    // Frame result with room for `MaxDraws` draws; the header and draws are contiguous as the wire
    // needs.
    template <std::size_t MaxDraws>
    struct Frame {
        HyprimateContinuationFrameResultV1 header{};
        std::array<HyprimateContinuationDrawV1, MaxDraws> draws{};
        static_assert(
            sizeof(HyprimateContinuationFrameResultV1) % alignof(HyprimateContinuationDrawV1) == 0);

        // Union of two positive rectangles {x, y, w, h}; empty rectangles are ignored.
        static void include(float (&a)[4], const float (&b)[4]) {
            if (!(b[2] > 0 && b[3] > 0)) return;
            if (!(a[2] > 0 && a[3] > 0)) {
                for (int i = 0; i < 4; ++i) a[i] = b[i];
                return;
            }
            const float x = a[0] < b[0] ? a[0] : b[0], y = a[1] < b[1] ? a[1] : b[1];
            const float r = a[0] + a[2] > b[0] + b[2] ? a[0] + a[2] : b[0] + b[2];
            const float t = a[1] + a[3] > b[1] + b[3] ? a[1] + a[3] : b[1] + b[3];
            a[0] = x;
            a[1] = y;
            a[2] = r - x;
            a[3] = t - y;
        }
        // One draw of `count` vertices from `first`, clipped to `clip` {x, y, w, h} (output
        // pixels). Placement follows the owner: under it while it draws, over the windows once it
        // is gone.
        bool add(std::uint64_t token,
            bool detached,
            std::uint32_t first,
            std::uint32_t count,
            const float (&clip)[4]) {
            if (header.draw_count == MaxDraws) return false;
            auto &draw = draws[header.draw_count++];
            draw = {};
            draw.producer_token = detached ? 0 : token;
            draw.placement =
                detached ? HyprimateContinuationPostWindows : HyprimateContinuationUnderOwner;
            draw.first = first;
            draw.count = count;
            for (int i = 0; i < 4; ++i) draw.clip[i] = clip[i];
            float footprint[4] = {
                header.footprint[0], header.footprint[1], header.footprint[2], header.footprint[3]};
            include(footprint, clip);
            for (int i = 0; i < 4; ++i) header.footprint[i] = footprint[i];
            return true;
        }
    };

    static_assert(offsetof(Frame<1>, draws) == sizeof(HyprimateContinuationFrameResultV1),
        "draws must immediately follow the frame result header");

    // Vertex storage; only the used prefix is uploaded each tick.
    template <typename Vertex, std::size_t Capacity>
    struct Vertices {
        std::array<Vertex, Capacity> data{};
        std::size_t used = 0;
        bool append(const Vertex &vertex) {
            if (used == Capacity) return false;
            data[used++] = vertex;
            return true;
        }
    };

    // What a policy's present() returns: the frame result (header followed by its draws) and the
    // upload for output 0, which may be a vertex prefix (draw layers) or a published view (replay).
    struct Present {
        HyprimateContinuationFrameResultV1 *result = nullptr;
        const void *upload = nullptr;
        std::uint32_t upload_bytes = 0;
    };

    // A view of one live owner handed to present().
    template <typename Owner>
    struct OwnerView {
        Owner &state;
        std::uint64_t token;
        bool detached;
    };

#if defined(__wasm32__)
    // Policy requirements:
    //   using Record = ...;                       trivially copyable, matching the manifest record
    //   using Owner = ...;                        per-owner simulation state
    //   static constexpr std::size_t MAX_OWNERS, MAX_RECORDS;
    //   static constexpr bool NEEDS_SIZE;          the layer needs a nonzero target size (draw
    //   layers) static void create(void *storage, std::uint64_t seed);     placement-new an Owner
    //   static void destroy(Owner &);
    //   static bool advance(Owner &, std::uint64_t revision, std::span<const Record>, double
    //   delta_s,
    //                       double progress_s, bool ended, bool cancelled);   false rejects the
    //                       input; revision counts this owner's advances from 1
    //   static bool done(const Owner &);                           true once nothing remains to
    //   draw static bool present(Layer &, const Clock &, const Output &, Present &out);
    // where each owner's `duration` (seconds) comes from its records' `duration` lane via
    // `Policy::duration(const Record &)`.
    template <typename Policy>
    class Layer {
      public:
        using Record = typename Policy::Record;
        using Owner = typename Policy::Owner;
        using Clock = HyprimateContinuationScreenV1;
        using Output = HyprimateContinuationOutputV1;
        static constexpr std::size_t MAX_OWNERS = Policy::MAX_OWNERS,
                                     MAX_RECORDS = Policy::MAX_RECORDS;
        static_assert(std::is_trivially_copyable_v<Record>);

        Layer() = default;
        Layer(const Layer &) = delete;
        Layer &operator=(const Layer &) = delete;
        Layer(Layer &&) = delete;
        Layer &operator=(Layer &&) = delete;

        // Owners live in slot storage until step() retires them; destroy any that remain.
        ~Layer() {
            for (auto &slot : m_slots_value2)
                if (slot.state) Policy::destroy(*slot.state);
        }

        int begin() {
            if (m_started) return -1;
            m_records_value2.start();
            m_batch_value2.start();
            m_started = true;
            return 0;
        }

        // Calls f(OwnerView) for every live owner in a stable order.
        template <typename F>
        bool for_each(F &&f) {
            for (auto &slot : m_slots_value2)
                if (slot.state)
                    if (!f(OwnerView<Owner>{*slot.state, slot.token, slot.detached})) return false;
            return true;
        }

        int step() {
            Clock clock{};
            Output output{};
            if (!m_started || hyprimate_continuation_screen(&clock) ||
                hyprimate_continuation_output(&output) || !clock.tick ||
                clock.tick <= m_last_tick || !std::isfinite(clock.delta_s) || clock.delta_s < 0 ||
                !output.stream_seed || !std::isfinite(output.logical[0]) ||
                !std::isfinite(output.logical[1]) || !std::isfinite(output.scale) ||
                output.scale <= 0)
                return -1;
            if (Policy::NEEDS_SIZE && (!clock.width || !clock.height)) return -1;
            if (!m_stream_seed)
                m_stream_seed = output.stream_seed;
            else if (m_stream_seed != output.stream_seed)
                return -1;

            const int count = hyprimate_continuation_record_count();
            if (count < 0 || count > static_cast<int>(m_records_value2.size()) ||
                (count && (hyprimate_continuation_read_records(0, m_records_value2.data(), count) ||
                              hyprimate_continuation_record_info(0, m_info.data(), count))))
                return -1;
            const int noticeCount = hyprimate_continuation_notice_count();
            if (noticeCount < 0 || noticeCount > static_cast<int>(m_notices_value2.size()) ||
                (noticeCount &&
                    hyprimate_continuation_read_notices(0, m_notices_value2.data(), noticeCount)))
                return -1;

            for (int i = 0; i < count; ++i) {
                const auto &m = m_info[i];
                const double duration = Policy::duration(m_records_value2[i]);
                if (!m.producer_token || !scope_valid(m.scope_tag, output) || m.reserved[0] ||
                    m.reserved[1] || !std::isfinite(m.progress) || m.progress < 0 ||
                    m.progress > 1 || !std::isfinite(duration) || duration <= 0)
                    return -1;
                auto *slot = find(m.producer_token, m.scope_tag);
                if (!slot || slot->finished || m.progress < slot->progress ||
                    (slot->duration && slot->duration != duration))
                    return -1;
                slot->duration = static_cast<float>(duration);
            }
            for (int i = 0; i < noticeCount; ++i) {
                const auto &n = m_notices_value2[i];
                if (!n.producer_token || !scope_valid(n.scope_tag, output) || n.reserved ||
                    !n.revision || n.kind > HyprimateContinuationOwnerDetached ||
                    !std::isfinite(n.progress) || n.progress < 0 || n.progress > 1 ||
                    !find_existing(n.producer_token, n.scope_tag))
                    return -1;
            }
            for (auto &slot : m_slots_value2)
                if (slot.state && !advance(slot, count, noticeCount, clock)) return -1;

            Present out{};
            if (!Policy::present(*this, clock, output, out) || !out.result) return -1;

            bool complete = m_seen;
            for (auto &slot : m_slots_value2)
                if (slot.state) {
                    if (slot.finished && Policy::done(*slot.state)) {
                        Policy::destroy(*slot.state);
                        slot = {};
                    } else
                        complete = false;
                }
            m_last_tick = clock.tick;
            out.result->version = 1;
            out.result->status =
                complete ? HyprimateContinuationComplete : HyprimateContinuationRunning;
            return hyprimate_upload(0, out.upload, out.upload_bytes) ||
                   hyprimate_continuation_frame_result(out.result);
        }

      private:
        struct Slot {
            alignas(Owner) unsigned char storage[sizeof(Owner)];
            Owner *state = nullptr;
            std::uint64_t token = 0, event_seed = 0, notice_revision = 0, revision = 0;
            std::uint32_t scope = 0;
            float duration = 0, progress = 0;
            bool finished = false, event_known = false, detached = false;
        };

        static bool scope_valid(std::uint32_t scope, const Output &output) {
            return scope ? scope == output.regular_scope || scope == output.special_scope
                         : !output.regular_scope && !output.special_scope;
        }
        Slot *find_existing(std::uint64_t token, std::uint32_t scope) {
            for (auto &slot : m_slots_value2)
                if (slot.token == token) return slot.scope == scope ? &slot : nullptr;
            return nullptr;
        }
        // Owners are created on first sight and keyed by (token, scope).
        Slot *find(std::uint64_t token, std::uint32_t scope) {
            for (auto &slot : m_slots_value2)
                if (slot.token == token) return slot.scope == scope ? &slot : nullptr;
            for (auto &slot : m_slots_value2)
                if (!slot.token) {
                    slot.token = token;
                    slot.scope = scope;
                    Policy::create(slot.storage, m_stream_seed ^ token);
                    slot.state = std::launder(reinterpret_cast<Owner *>(slot.storage));
                    m_seen = true;
                    return &slot;
                }
            return nullptr;
        }
        // Feeds one owner its records (split where progress changes) and its notices, in order.
        bool advance(Slot &slot, int count, int notice_count, const Clock &clock) {
            std::size_t size = 0;
            float progress = slot.progress;
            double delta = clock.delta_s;
            const auto flush = [&]() {
                if (!Policy::advance(*slot.state,
                        slot.revision + 1,
                        std::span<const Record>(m_batch_value2.data(), size),
                        delta,
                        double(progress) * slot.duration,
                        false,
                        false))
                    return false;
                ++slot.revision;
                delta = 0;
                size = 0;
                slot.progress = progress;
                return true;
            };
            for (int i = 0; i < count; ++i)
                if (m_info[i].producer_token == slot.token) {
                    if (m_info[i].progress < progress) return false;
                    if (size && m_info[i].progress != progress && !flush()) return false;
                    progress = m_info[i].progress;
                    m_batch_value2[size++] = m_records_value2[i];
                }
            if (!flush()) return false;
            for (int i = 0; i < notice_count; ++i)
                if (m_notices_value2[i].producer_token == slot.token) {
                    const auto &n = m_notices_value2[i];
                    const bool detached = n.kind == HyprimateContinuationOwnerDetached;
                    // Terminal notices and OwnerDetached repeat the revision of the last accepted
                    // data.
                    const bool sameRevisionOk = detached ||
                                                n.kind == HyprimateContinuationCompleted ||
                                                n.kind == HyprimateContinuationInterrupted;
                    if ((!detached && slot.finished) || (detached && slot.detached) ||
                        n.scope_tag != slot.scope ||
                        (sameRevisionOk ? n.revision < slot.notice_revision
                                        : n.revision <= slot.notice_revision) ||
                        (slot.event_known && n.event_seed != slot.event_seed) ||
                        (!detached && n.progress < slot.progress))
                        return false;
                    // OwnerDetached may share a tick with later data, so its progress can lag.
                    slot.event_seed = n.event_seed;
                    slot.event_known = true;
                    slot.notice_revision = n.revision;
                    if (!detached) slot.progress = n.progress;
                    if (detached) {
                        slot.detached = true;
                        continue;
                    }
                    const bool ended = n.kind == HyprimateContinuationCompleted;
                    const bool cancelled = n.kind == HyprimateContinuationInterrupted;
                    if (!Policy::advance(*slot.state,
                            slot.revision + 1,
                            {},
                            0,
                            double(slot.progress) * slot.duration,
                            ended,
                            cancelled))
                        return false;
                    ++slot.revision;
                    slot.finished = ended || cancelled;
                }
            return true;
        }

        std::array<Slot, MAX_OWNERS> m_slots_value2{};
        // Explicit placement construction at begin starts the record array lifetime without storing
        // nonzero defaults in the guest's static data segment.
        struct RecordArray {
            static_assert(MAX_RECORDS > 0);
            alignas(Record) std::byte storage[sizeof(Record) * MAX_RECORDS]{};
            Record *records = nullptr;
            void start() {
                records = ::new (static_cast<void *>(storage)) Record[MAX_RECORDS];
            }
            Record *data() {
                return records;
            }
            Record &operator[](std::size_t index) {
                return records[index];
            }
            static constexpr std::size_t size() {
                return MAX_RECORDS;
            }
        };
        RecordArray m_records_value2{}, m_batch_value2{};
        std::array<HyprimateContinuationRecordInfoV1, MAX_RECORDS> m_info{};
        std::array<HyprimateContinuationNoticeV1, MAX_RECORDS> m_notices_value2{};
        std::uint64_t m_stream_seed = 0, m_last_tick = 0;
        bool m_started = false, m_seen = false;
    };

#endif

}  // namespace hyprimate::screen

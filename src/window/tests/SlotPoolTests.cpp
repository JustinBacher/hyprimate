#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "Check.hpp"
#include "window/SlotPool.hpp"

namespace {
    struct State {
        explicit State(int number) : value(number) {
            if (number == -1) {
                throw std::runtime_error("construction failed");
            }
        }
        ~State() = default;
        State(const State &) = delete;
        State &operator=(const State &) = delete;
        State(State &&) = delete;
        State &operator=(State &&) = delete;
        int value;
    };

    void construction_reserves_only_its_own_slot() {
        struct Constructed {
            int value;
            explicit Constructed(int value_value, const std::function<void()> &during = {})
                : value(value_value) {
                if (during) during();
            }
        };
        using Pool = hyprimate::CSlotPool<Constructed>;
        for (bool fail : {false, true}) {
            Pool pool;
            auto nested = Pool::INVALID_HANDLE;
            auto outer = Pool::INVALID_HANDLE;
            try {
                outer = pool.emplace(11, [&] {
                    CHECK(pool.size() == 0);
                    nested = pool.emplace(22);
                    if (fail) throw std::runtime_error("outer constructor");
                });
            } catch (const std::runtime_error &) {
                CHECK(fail);
            }
            const auto *kept = pool.get(nested);
            CHECK(kept && kept->value == 22);
            if (fail) {
                CHECK(pool.size() == 1);
                CHECK(pool.emplace(33).index == 0);
                CHECK(pool.get(nested) == kept && kept && kept->value == 22);
            } else {
                CHECK(pool.size() == 2 && outer != nested);
                const auto *built = pool.get(outer);
                CHECK(built && built->value == 11);
            }
        }
    }

    struct ReentrantState {
        std::function<void()> on_destroy;
        ~ReentrantState() {
            if (on_destroy) {
                on_destroy();
            }
        }
    };

    using ReentrantPool = hyprimate::CSlotPool<ReentrantState>;
    using StatePool = hyprimate::CSlotPool<State>;

    std::vector<std::uint32_t> snapshot_indices(const ReentrantPool &pool) {
        std::vector<std::uint32_t> visited;
        pool.for_each([&](ReentrantPool::SHandle handle, const ReentrantState &state) {
            CHECK(pool.get(handle) == &state);
            visited.push_back(handle.index);
        });
        return visited;
    }

    std::vector<std::pair<std::uint32_t, int>> snapshot_states(const StatePool &pool) {
        std::vector<std::pair<std::uint32_t, int>> visited;
        pool.for_each([&](StatePool::SHandle handle, const State &state) {
            CHECK(pool.get(handle) == &state);
            visited.emplace_back(handle.index, state.value);
        });
        return visited;
    }

    void hide_slot_until_destruction_finishes() {
        using Pool = ReentrantPool;
        Pool pool;
        const auto erasing = pool.emplace();
        const auto other = pool.emplace();
        auto replacement = Pool::INVALID_HANDLE;
        pool.get(erasing)->on_destroy = [&] {
            const auto &read_only = pool;
            CHECK(pool.size() == 1);
            CHECK(read_only.get(erasing) == nullptr);
            CHECK(pool.get(erasing) == nullptr);
            if (pool.get(erasing)) {
                return;  // Avoid reentering destruction when the visibility check fails.
            }
            CHECK(!pool.erase(erasing));
            // The slot being destroyed is in the same block, but must not be visited.
            CHECK(snapshot_indices(pool) == std::vector<std::uint32_t>{other.index});
            pool.clear();
            CHECK(pool.size() == 0);
            CHECK(pool.get(other) == nullptr);
            replacement = pool.emplace();
            CHECK(replacement.index != erasing.index);
            CHECK(snapshot_indices(pool) == std::vector<std::uint32_t>{replacement.index});
        };
        CHECK(pool.erase(erasing));
        CHECK(pool.get(replacement) != nullptr);
        const auto reused = pool.emplace();
        CHECK(reused.index == erasing.index);
        CHECK(pool.get(erasing) == nullptr);
        CHECK(pool.size() == 2);
    }

    void sparse_traversal_across_blocks() {
        using Pool = StatePool;
        Pool pool;
        constexpr std::uint32_t count = 200;
        std::vector<Pool::SHandle> by_index(count);
        std::vector<int> value_by_index(count);
        for (int sequence = 0; sequence < static_cast<int>(count); ++sequence) {
            const auto handle = pool.emplace(sequence);
            CHECK(handle.index < count);
            if (handle.index >= count) {
                return;  // Avoid indexing past the records above on failure.
            }
            by_index[handle.index] = handle;
            value_by_index[handle.index] = sequence;
            CHECK(pool.get(handle)->value == sequence);
        }
        // Keep the first/last slots of blocks 0, 2 and 3, leaving block 1 (64..127) vacant.
        const std::vector<std::uint32_t> keepers{0, 63, 128, 129, 199};
        for (std::uint32_t index = 0; index < count; ++index) {
            bool keep = false;
            for (const auto keeper : keepers) {
                keep = keep || index == keeper;
            }
            if (!keep) {
                CHECK(pool.erase(by_index[index]));
                CHECK(pool.get(by_index[index]) == nullptr);
            }
        }
        CHECK(pool.size() == keepers.size());

        std::vector<std::pair<std::uint32_t, int>> expected;
        for (const auto keeper : keepers) {
            expected.emplace_back(keeper, value_by_index[keeper]);
        }
        CHECK(snapshot_states(pool) == expected);

        // A throwing construction must not consume or mark occupied the slot it tried.
        try {
            (void)pool.emplace(-1);
            CHECK(false);
        } catch (const std::runtime_error &) {
            // Expected construction failure; occupancy and size are checked below.
        }
        CHECK(pool.size() == keepers.size());
        CHECK(snapshot_states(pool) == expected);

        const auto replacement = pool.emplace(777);
        CHECK(replacement.index == 198U);
        CHECK(pool.get(replacement)->value == 777);
        expected.insert(expected.end() - 1, std::pair<std::uint32_t, int>{198, 777});
        CHECK(snapshot_states(pool) == expected);

        std::size_t visits_before_throw = 0;
        try {
            pool.for_each([&](Pool::SHandle, State &) {
                ++visits_before_throw;
                if (visits_before_throw == 2) {
                    throw std::runtime_error("traversal stopped");
                }
            });
            CHECK(false);
        } catch (const std::runtime_error &) {
            // Expected traversal failure; the pool must be traversable again below.
        }
        CHECK(visits_before_throw == 2);
        CHECK(pool.size() == expected.size());
        CHECK(snapshot_states(pool) == expected);

        // Growth past the occupied blocks must not disturb the sparse traversal, and a slot
        // occupied in the new block is visited last.
        pool.reserve(512);
        CHECK(snapshot_states(pool) == expected);
        const auto tail = pool.emplace(888);
        CHECK(tail.index == 448U);
        CHECK(pool.get(tail)->value == 888);
        expected.emplace_back(448, 888);
        CHECK(snapshot_states(pool) == expected);
    }

    void throwing_emplacement_that_grows() {
        using Pool = StatePool;
        Pool pool;
        pool.reserve(2);
        const auto first = pool.emplace(10);
        const auto second = pool.emplace(20);
        CHECK(first.index == 0U);
        CHECK(second.index == 1U);
        std::vector<std::pair<std::uint32_t, int>> expected{{0, 10}, {1, 20}};
        CHECK(snapshot_states(pool) == expected);

        // This emplacement grows the pool before the constructor throws, so the new
        // block exists but its first slot must remain unoccupied and on the free list.
        try {
            (void)pool.emplace(-1);
            CHECK(false);
        } catch (const std::runtime_error &) {
            // Expected construction failure; occupancy and size are checked below.
        }
        CHECK(pool.size() == 2);
        CHECK(snapshot_states(pool) == expected);

        const auto replacement = pool.emplace(30);
        CHECK(replacement.index == 2U);
        CHECK(pool.get(replacement)->value == 30);
        expected.emplace_back(2, 30);
        CHECK(snapshot_states(pool) == expected);
    }

    void erase_and_replace_during_same_block_traversal() {
        using Pool = StatePool;
        Pool pool;
        pool.reserve(64);
        std::vector<Pool::SHandle> handles;
        for (int value = 0; value < 10; ++value) {
            handles.push_back(pool.emplace(value));
        }
        for (std::size_t index = 0; index < handles.size(); ++index) {
            CHECK(handles[index].index == index);
        }

        auto replacement_at_5 = Pool::INVALID_HANDLE;
        auto replacement_at_1 = Pool::INVALID_HANDLE;
        std::vector<std::pair<std::uint32_t, int>> visited;
        std::vector<std::pair<std::uint32_t, int>> visible_at_2;
        pool.for_each([&](Pool::SHandle handle, State &state) {
            const int valueAtVisit = state.value;
            if (handle.index == 0U) {
                // Erasing and replacing a later slot in the same block: the traversal must
                // visit the replacement, not the erased handle, when it reaches index 5.
                CHECK(pool.erase(handles[5]));
                replacement_at_5 = pool.emplace(555);
                CHECK(replacement_at_5.index == 5U);
                CHECK(replacement_at_5 != handles[5]);
            } else if (handle.index == 1U) {
                // Erasing the current slot and replacing it: the replacement sits behind
                // the traversal cursor, so it is not visited again in this pass. `state`
                // is not used after this point.
                CHECK(pool.erase(handles[1]));
                replacement_at_1 = pool.emplace(666);
                CHECK(replacement_at_1.index == 1U);
                CHECK(replacement_at_1 != handles[1]);
            } else if (handle.index == 2U) {
                // Erasing a later slot without replacing it: a reentrant traversal now
                // must skip index 4, and so must this traversal when it resumes.
                CHECK(pool.erase(handles[4]));
                visible_at_2 = snapshot_states(pool);
            } else if (handle.index == 5U) {
                CHECK(handle == replacement_at_5);
            }
            visited.emplace_back(handle.index, valueAtVisit);
        });

        const std::vector<std::pair<std::uint32_t, int>> expected{
            {0, 0}, {1, 1}, {2, 2}, {3, 3}, {5, 555}, {6, 6}, {7, 7}, {8, 8}, {9, 9}};
        CHECK(visited == expected);
        const std::vector<std::pair<std::uint32_t, int>> expectedAt2{
            {0, 0}, {1, 666}, {2, 2}, {3, 3}, {5, 555}, {6, 6}, {7, 7}, {8, 8}, {9, 9}};
        CHECK(visible_at_2 == expectedAt2);
        CHECK(pool.size() == 9);
        CHECK(pool.get(handles[1]) == nullptr);
        CHECK(pool.get(replacement_at_1)->value == 666);
        CHECK(pool.get(handles[4]) == nullptr);
        CHECK(pool.get(handles[5]) == nullptr);
        CHECK(pool.get(replacement_at_5)->value == 555);
        // A fresh traversal sees the replacement at index 1 in its ascending position.
        CHECK(snapshot_states(pool) == expectedAt2);
    }
}  // namespace

int main() try {
    construction_reserves_only_its_own_slot();
    hide_slot_until_destruction_finishes();
    sparse_traversal_across_blocks();
    throwing_emplacement_that_grows();
    erase_and_replace_during_same_block_traversal();
    using Pool = hyprimate::CSlotPool<State>;
    constexpr auto invalid = Pool::INVALID_HANDLE;
    static_assert(Pool::SHandle{} == invalid);
    Pool pool;
    CHECK(pool.get(invalid) == nullptr);
    CHECK(!pool.erase(invalid));
    pool.reserve(2);
    const auto first = pool.emplace(10);
    const State *address = pool.get(first);
    CHECK(address != nullptr);
    const auto erased = pool.emplace(20);
    CHECK(pool.erase(erased));
    CHECK(pool.get(erased) == nullptr);
    CHECK(!pool.erase(erased));
    const auto replacement = pool.emplace(30);
    CHECK(replacement.index == erased.index);
    CHECK(replacement != erased);
    CHECK(pool.get(erased) == nullptr);
    CHECK(pool.get(replacement)->value == 30);

    std::vector<Pool::SHandle> handles{first, replacement};
    for (int i = 0; i < 200; ++i) {
        handles.push_back(pool.emplace(i));
    }
    CHECK(pool.get(first) == address);
    CHECK(address->value == 10);
    CHECK(pool.size() == handles.size());
    std::size_t visited = 0;
    const Pool &const_pool = pool;
    const_pool.for_each([&](Pool::SHandle handle, const State &state) {
        CHECK(const_pool.get(handle) == &state);
        ++visited;
    });
    CHECK(visited == handles.size());
    pool.for_each([](Pool::SHandle, State &state) { ++state.value; });
    CHECK(pool.get(first)->value == 11);

    try {
        (void)pool.emplace(-1);
        CHECK(false);
    } catch (const std::runtime_error &) {
        CHECK(pool.size() == handles.size());
    }
    const auto afterFailure = pool.emplace(99);
    handles.push_back(afterFailure);
    CHECK(pool.get(afterFailure)->value == 99);
    pool.clear();
    CHECK(pool.size() == 0);
    for (const auto handleValue : handles) {
        CHECK(pool.get(handleValue) == nullptr);
    }
    visited = 0;
    pool.for_each([&](Pool::SHandle, State &) { ++visited; });
    CHECK(visited == 0);
    const auto afterClear = pool.emplace(42);
    for (const auto handleValue : handles) {
        CHECK(handleValue != afterClear);
        CHECK(pool.get(handleValue) == nullptr);
    }
    CHECK(pool.get(afterClear)->value == 42);
    return g_failures == 0 ? 0 : 1;
} catch (const std::exception &) {
    return 1;
}

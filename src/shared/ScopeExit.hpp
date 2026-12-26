#pragma once

#include <concepts>
#include <type_traits>
#include <utility>

namespace hyprimate {

    template <std::invocable F>
    class [[nodiscard]] ScopeExit {
      public:
        explicit ScopeExit(F fn) noexcept(std::is_nothrow_move_constructible_v<F>)
            : fn(std::move(fn)), active(true) {
        }

        ~ScopeExit() noexcept {
            if (active) {
                fn();
            }
        }

        void release() noexcept {
            active = false;
        }

        ScopeExit(const ScopeExit &) = delete;
        ScopeExit &operator=(const ScopeExit &) = delete;
        ScopeExit(ScopeExit &&) = delete;
        ScopeExit &operator=(ScopeExit &&) = delete;

      private:
        F fn;
        bool active;
    };

    template <class F>
    ScopeExit(F) -> ScopeExit<F>;

}  // namespace hyprimate

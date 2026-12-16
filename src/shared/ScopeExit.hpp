#pragma once

#include <concepts>
#include <type_traits>
#include <utility>

namespace hyprimate {

    template <std::invocable F>
    class [[nodiscard]] ScopeExit {
      public:
        explicit ScopeExit(F fn) noexcept(std::is_nothrow_move_constructible_v<F>)
            : fn_(std::move(fn)), active_(true) {
        }

        ~ScopeExit() noexcept {
            if (active_) fn_();
        }

        void release() noexcept {
            active_ = false;
        }

        ScopeExit(const ScopeExit &) = delete;
        ScopeExit &operator=(const ScopeExit &) = delete;
        ScopeExit(ScopeExit &&) = delete;
        ScopeExit &operator=(ScopeExit &&) = delete;

      private:
        F fn_;
        bool active_;
    };

    template <class F>
    ScopeExit(F) -> ScopeExit<F>;

}  // namespace hyprimate

#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <string>

#include <hyprland/src/plugins/PluginAPI.hpp>

namespace hyprimate::workspace {
    // Owns every Hyprland function hook the workspace animation installs:
    // the hook slots, exact-signature symbol lookup, installation (with
    // rollback), the active-owner lookup consulted by every trampoline, the
    // original-function accessors, and release in reverse install order.
    //
    // The trampoline bodies themselves stay with the capture/turn logic in
    // WorkspaceAnimation.cpp (a later wave owns that split); this bridge owns
    // their registration, originals, and teardown. Deferred teardown is
    // unchanged: callers pin the owner with WorkspaceHookLifetime::Scope
    // around a trampoline and route shutdown through that lifetime, so
    // release() here only runs once no callback is in flight.
    class WorkspaceHookBridge {
      public:
        // Classification of each installed hook, in install order. release()
        // walks this in reverse, matching the historical removal order.
        enum class Hook : std::size_t {
            Change,
            Special,
            Move,
            Swap,
            Animate,
            Render,
            RenderOutput,
            Drag,
            Blur,
            Window,
            Layer,
            GestureBegin,
            GestureEnd,
            GestureCancel,
            Count,
        };

        struct InstallSpec {
            const char *name;
            const char *signature;
            const void *replacement;
            Hook hook;
            bool optional = false;
        };

        // The one active animation owner, consulted by hook trampolines.
        // Stored as void* here so this header stays free of the Impl type;
        // callers recover it with active<Impl>().
        [[nodiscard]] static void *active_owner() noexcept;
        template <class Owner>
        [[nodiscard]] static Owner *active() noexcept {
            return static_cast<Owner *>(active_owner());
        }
        static void activate(void *owner) noexcept;
        static void deactivate(void *owner) noexcept;

        // The address of the unique exported function whose demangled name
        // exactly matches signature among name's matches, else nullptr.
        [[nodiscard]] static void *resolve_exact(
            HANDLE handle, const char *name, const char *signature);

        // Activates owner, then hooks every spec in order. An optional spec
        // that cannot be hooked is skipped with a warning; a required spec
        // rolls back every hook installed so far (reverse order), deactivates
        // owner, and reports failure in error. On success the owner stays
        // active until release()/deactivate().
        bool install(
            HANDLE handle, std::span<const InstallSpec> specs, void *owner, std::string &error);
        // Removes every installed hook in reverse install order and nulls
        // its slot. Does not touch the active owner.
        void release(HANDLE handle);

        CFunctionHook *&slot(Hook hook) noexcept {
            return m_hooks[static_cast<std::size_t>(hook)];
        }
        [[nodiscard]] CFunctionHook *hook(Hook hook) const noexcept {
            return m_hooks[static_cast<std::size_t>(hook)];
        }
        [[nodiscard]] bool installed(Hook hook) const noexcept {
            return this->hook(hook) != nullptr;
        }
        [[nodiscard]] void *original(Hook hook) const noexcept {
            CFunctionHook *installed_hook = this->hook(hook);
            return installed_hook != nullptr ? installed_hook->m_original : nullptr;
        }
        template <class Fn>
        [[nodiscard]] Fn original(Hook hook) const noexcept {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Hyprland exposes
            // original hook functions as void pointers.
            return reinterpret_cast<Fn>(original(hook));
        }

      private:
        std::array<CFunctionHook *, static_cast<std::size_t>(Hook::Count)> m_hooks{};
    };
}  // namespace hyprimate::workspace

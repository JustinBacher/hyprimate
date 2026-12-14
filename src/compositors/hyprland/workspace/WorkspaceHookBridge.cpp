#include <cstddef>

#include <hyprland/src/debug/log/Logger.hpp>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "compositors/hyprland/workspace/WorkspaceHookBridge.hpp"

namespace {
    // Single storage behind WorkspaceHookBridge::active_owner() and the
    // legacy Impl::s_active alias declared in WorkspaceAnimationImpl.hpp.
    CWorkspaceAnimation::Impl *s_active_owner = nullptr;
}  // namespace

// Legacy alias for capture/preview/style TUs that still name Impl::s_active
// directly; the storage is owned by the hook bridge. Remove with that wave.
CWorkspaceAnimation::Impl *&CWorkspaceAnimation::Impl::s_active = s_active_owner;

namespace hyprimate::workspace {

    void *WorkspaceHookBridge::active_owner() noexcept {
        return s_active_owner;
    }

    void WorkspaceHookBridge::activate(void *owner) noexcept {
        s_active_owner = static_cast<CWorkspaceAnimation::Impl *>(owner);
    }

    void WorkspaceHookBridge::deactivate(void *owner) noexcept {
        if (s_active_owner == static_cast<CWorkspaceAnimation::Impl *>(owner)) {
            s_active_owner = nullptr;
        }
    }

    void *WorkspaceHookBridge::resolve_exact(
        HANDLE handle, const char *name, const char *signature) {
        void *result = nullptr;
        int count = 0;
        for (const auto &match : HyprlandAPI::findFunctionsByName(handle, name)) {
            if (match.demangled == signature) {
                result = match.address;
                ++count;
            }
        }
        return count == 1 ? result : nullptr;
    }

    bool WorkspaceHookBridge::install(
        HANDLE handle, std::span<const InstallSpec> specs, void *owner, std::string &error) {
        activate(owner);
        for (const auto &spec : specs) {
            void *const ADDRESS = resolve_exact(handle, spec.name, spec.signature);
            if (ADDRESS != nullptr) {
                slot(spec.hook) =
                    HyprlandAPI::createFunctionHook(handle, ADDRESS, spec.replacement);
                if (slot(spec.hook) != nullptr && slot(spec.hook)->hook()) {
                    continue;
                }
                if (slot(spec.hook) != nullptr) {
                    HyprlandAPI::removeFunctionHook(handle, slot(spec.hook));
                    slot(spec.hook) = nullptr;
                }
            }
            if (spec.optional) {
                LOG(Log::WARN,
                    "[hyprimate] workspace capture capability unavailable: {}",
                    spec.name);
                continue;
            }
            error = std::string("workspace hook unavailable: ") + spec.name;
            release(handle);
            deactivate(owner);
            return false;
        }
        return true;
    }

    void WorkspaceHookBridge::release(HANDLE handle) {
        for (std::size_t index = static_cast<std::size_t>(Hook::Count); index-- > 0;) {
            CFunctionHook *const installed_hook = m_hooks[index];
            if (installed_hook != nullptr) {
                HyprlandAPI::removeFunctionHook(handle, installed_hook);
            }
            m_hooks[index] = nullptr;
        }
    }

}  // namespace hyprimate::workspace

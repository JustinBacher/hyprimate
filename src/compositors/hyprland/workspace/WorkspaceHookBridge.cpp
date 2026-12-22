#include <cstddef>

#include <hyprland/src/debug/log/Logger.hpp>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "compositors/hyprland/workspace/WorkspaceHookBridge.hpp"

namespace {
    // Single storage behind WorkspaceHookBridge::active_owner().
    CWorkspaceAnimation::Impl *s_active_owner = nullptr;
}  // namespace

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
            const void *const address = resolve_exact(handle, spec.name, spec.signature);
            if (address != nullptr) {
                slot(spec.hook) =
                    HyprlandAPI::createFunctionHook(handle, address, spec.replacement);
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
            CFunctionHook *const installedHook = m_hooks[index];
            if (installedHook != nullptr) {
                HyprlandAPI::removeFunctionHook(handle, installedHook);
            }
            m_hooks[index] = nullptr;
        }
    }

}  // namespace hyprimate::workspace

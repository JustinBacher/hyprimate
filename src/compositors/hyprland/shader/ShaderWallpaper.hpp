#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "compositors/hyprland/shader/HyprEnvironment.hpp"
#include "compositors/hyprland/shader/HyprWallpaperSource.hpp"

class CHyprWindowPort;

namespace hyprimate::shader {
    struct Environment;

    // Owns the monitor listeners and native background passes for one plugin runtime.
    class ShaderWallpaper {
      public:
        explicit ShaderWallpaper(CHyprWindowPort &port);
        ~ShaderWallpaper();
        ShaderWallpaper(const ShaderWallpaper &) = delete;
        ShaderWallpaper &operator=(const ShaderWallpaper &) = delete;
        ShaderWallpaper(ShaderWallpaper &&) = delete;
        ShaderWallpaper &operator=(ShaderWallpaper &&) = delete;

        // Empty path restores native wallpaper. Zero duration runs continuously.
        // A failed replacement leaves the current program and output states intact.
        void configure(const std::string &path,
            const std::string &parameters,
            int duration_ms,
            const std::string &source_namespace);
        void shutdown();

        // Object-owned environment / wallpaper access (H-07): the sole owner of
        // the configured source namespace and per-output environment state.
        // Lifetimes: every call requires *this (and its Impl) alive and not
        // shutdown(); the returned namespace view is borrowed from Impl storage
        // and is invalidated by the next configure()/shutdown()/destruction of
        // this object — re-query instead of caching it. WindowEnvironment and
        // OriginalWallpaper results are borrowed only for the enclosing
        // synchronous draw; resolve again at the next draw.
        [[nodiscard]] std::string_view configured_wallpaper_namespace() const noexcept;
        [[nodiscard]] OriginalWallpaper original_wallpaper(const PHLMONITOR &monitor) const;
        [[nodiscard]] WindowEnvironment window_environment(Render::CRenderContext &ctx,
            const Environment &request,
            const std::array<float, 4> &physical_box);
        void emit_environment(Render::CRenderContext &ctx,
            const Environment &request,
            std::uint64_t window,
            GLuint texture);

      private:
        class Impl;
        std::unique_ptr<Impl> m_impl;
    };
}  // namespace hyprimate::shader

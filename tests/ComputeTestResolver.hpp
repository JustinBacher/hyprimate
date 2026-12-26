#pragma once

#include <EGL/egl.h>

#include "compute/Compute.hpp"

namespace compute_test {

    inline hyprimate::compute::GlResolver::Proc resolve_egl(const char *name, void *) noexcept {
        return reinterpret_cast<hyprimate::compute::GlResolver::Proc>(eglGetProcAddress(name));
    }

    // NOLINTNEXTLINE(misc-const-correctness): fixed callback signature
    inline bool egl_context_current(void *owner) noexcept {
        return owner != nullptr &&
               eglGetCurrentContext() == *static_cast<const EGLContext *>(owner);
    }

    inline hyprimate::compute::GlResolver egl_resolver(EGLContext &owner) noexcept {
        return {resolve_egl, egl_context_current, &owner};
    }

}  // namespace compute_test

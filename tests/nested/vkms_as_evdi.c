// Test-only LD_PRELOAD shim for the private DRM/vkms evidence session.
//
// vkms is KMS-only: it has no render node, so Aquamarine cannot create the EGL
// renderer it asks of every secondary GPU, and the vkms output never gets a frame.
// Aquamarine already supports that situation for DisplayLink (`evdi`): no secondary
// renderer, frames rendered on the primary GPU and copied to a dumb scanout buffer.
// It selects that path by the DRM driver name, so report vkms under that name.
//
// Only the private compositor in tests/nested/compute_evidence.py DrmSession loads
// this; it is never installed and never touches the user's session.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <string.h>
#include <xf86drm.h>

drmVersionPtr drmGetVersion(int fd) {
    static drmVersionPtr (*real)(int);
    if (!real) real = (drmVersionPtr (*)(int))dlsym(RTLD_NEXT, "drmGetVersion");
    drmVersionPtr version = real(fd);
    // "vkms" and "evdi" are both four bytes, so the name is rewritten in place.
    if (version && version->name && version->name_len == 4 && memcmp(version->name, "vkms", 4) == 0)
        memcpy(version->name, "evdi", 4);
    return version;
}

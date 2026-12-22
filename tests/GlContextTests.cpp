#include <array>
#include <semaphore>
#include <thread>

#include "Check.hpp"
#include "GlHarness.hpp"
#include "SheetShadeEgl.hpp"
#include "compositors/hyprland/gl/NativeRetirement.hpp"
#include "gl/ContextOwnerState.hpp"
#include "gl/EglContext.hpp"

namespace {
    struct OwnerCalls {
        unsigned standalone = 0;
        unsigned checked = 0;
    };

    struct Owner : hyprimate::gl::EglContextId {
        OwnerCalls &calls;

        bool ensure_current() const {
            ++calls.standalone;
            return current();
        }
        bool ensure_current(const hyprimate::gl::EglContextId &checked) const noexcept {
            ++calls.checked;
            return valid() && *this == checked;
        }
    };
    struct NativeBuffer {
        GLuint name;
        EGLContext &destroyed_in;
        ~NativeBuffer() {
            destroyed_in = eglGetCurrentContext();
            glDeleteBuffers(1, &name);
        }
    };
}  // namespace

int main() {
    const gl_harness::CContext fixture(8, 8);
    if (!fixture.valid()) return 1;
    const EGLDisplay display = eglGetCurrentDisplay();
    const EGLContext caller = eglGetCurrentContext();
    const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
    EGLint config_id = 0, count = 0;
    EGLConfig config{};
    if (!eglQueryContext(display, caller, EGL_CONFIG_ID, &config_id)) return 1;
    const std::array filter{EGL_CONFIG_ID, config_id, EGL_NONE};
    if (!eglChooseConfig(display, filter.data(), &config, 1, &count) || count != 1) return 1;
    const std::array attrs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const std::array size{EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    const EGLContext owner = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs.data());
    const EGLSurface read = eglCreatePbufferSurface(display, config, size.data());
    if (owner == EGL_NO_CONTEXT || read == EGL_NO_SURFACE ||
        !eglMakeCurrent(display, draw, read, caller))
        return 1;
    sheet_shade_test::run(display, draw, config, caller, owner);
    if (!eglMakeCurrent(display, draw, read, caller)) return 1;

    const auto newBuffer = [] {
        GLuint buffer = 0;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        return buffer;
    };
    const GLuint callerBuffer = newBuffer();
    GLuint owner_buffer = 0, cached_name = 0, borrowed_name = 0;
    const hyprimate::gl::EglContextId target{display, owner};
    using Retained =
        hyprimate::gl::NativeRetirement<NativeBuffer, Owner, hyprimate::gl::ScopedEglContext>;
    OwnerCalls calls;
    Retained retained;
    const Owner origin{target, calls};
    using hyprimate::gl::ContextOwnerState;
    using hyprimate::gl::EglContextId;
    using hyprimate::gl::detail::classify_context_owner;
    const EglContextId callerId{display, caller};
    CHECK(callerId.current());
    CHECK(classify_context_owner({}, callerId, false) == ContextOwnerState::Current);
    CHECK(classify_context_owner(callerId, callerId, true) == ContextOwnerState::Current);
    CHECK(classify_context_owner(callerId, callerId, false) == ContextOwnerState::Replaced);
    CHECK(classify_context_owner(callerId, {}, true) == ContextOwnerState::Unavailable);
    const EglContextId differentDisplay{reinterpret_cast<EGLDisplay>(&config), caller};
    CHECK(classify_context_owner(callerId, differentDisplay, true) == ContextOwnerState::Replaced);
    EGLContext cached_destroyed = EGL_NO_CONTEXT, borrowed_destroyed = EGL_NO_CONTEXT;
    SP<NativeBuffer> cached, borrowed;
    {
        const hyprimate::gl::ScopedEglContext enter(target);
        if (!enter || eglGetCurrentContext() != owner) return 1;
        CHECK(target.current());
        CHECK(!callerId.current());
        CHECK(classify_context_owner(callerId, target, true) == ContextOwnerState::Replaced);
        CHECK(classify_context_owner(target, target, true) == ContextOwnerState::Current);
        CHECK(classify_context_owner(target, target, false) == ContextOwnerState::Replaced);
        owner_buffer = newBuffer();
        cached = makeShared<NativeBuffer>(newBuffer(), cached_destroyed);
        borrowed = makeShared<NativeBuffer>(newBuffer(), borrowed_destroyed);
        cached_name = cached->name;
        borrowed_name = borrowed->name;
        retained.keep(cached, origin);
        CHECK(retained.current(cached));
        CHECK(calls.standalone == 1 && calls.checked == 0);
        const hyprimate::gl::EglContextId checked{eglGetCurrentDisplay(), eglGetCurrentContext()};
        CHECK(retained.current(cached, checked));
        CHECK(calls.standalone == 1 && calls.checked == 1);
        CHECK(!retained.current(borrowed, checked));
        CHECK(calls.standalone == 1 && calls.checked == 1);
    }
    // Independent namespaces may or may not reuse names; the foreign sentinels must survive
    // either way, including when the driver supplies a numeric collision.
    if (!owner_buffer || !callerBuffer || !cached_name || !borrowed_name) return 1;
    CHECK(eglGetCurrentContext() == caller);
    CHECK(!retained.current(cached));
    const hyprimate::gl::EglContextId callerIdentity{
        eglGetCurrentDisplay(), eglGetCurrentContext()};
    CHECK(!retained.current(cached, callerIdentity));
    CHECK(calls.standalone == 2 && calls.checked == 2);
    const GLuint secondCaller = newBuffer(), thirdCaller = newBuffer();
    if (!secondCaller || !thirdCaller) return 1;
    // The native pool still owns this borrowed reference. Never pin it in order to retire ours.
    auto pool = borrowed;
    retained.drop_borrowed(borrowed, origin);
    CHECK(pool.strongRef() == 1);
    CHECK(eglGetCurrentSurface(EGL_READ) == read);
    CHECK(eglGetCurrentSurface(EGL_DRAW) == draw);

    std::binary_semaphore occupied(0), release(0);
    EGLBoolean worker_current = EGL_FALSE;
    std::thread worker([&] {
        worker_current = eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, owner);
        occupied.release();
        release.acquire();
        if (worker_current) eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglReleaseThread();
    });
    occupied.acquire();
    CHECK(worker_current == EGL_TRUE);
    if (worker_current) {
        const hyprimate::gl::ScopedEglContext busy(target);
        cached.reset();
        retained.drop_borrowed(pool, origin);  // Now the last reference; must defer deletion.
        retained.collect();
        CHECK(cached_destroyed == EGL_NO_CONTEXT && borrowed_destroyed == EGL_NO_CONTEXT);
        CHECK(glIsBuffer(secondCaller) && glIsBuffer(thirdCaller));
        CHECK(!busy);
        if (busy) glDeleteBuffers(1, &owner_buffer);
        CHECK(glIsBuffer(callerBuffer));
        CHECK(eglGetCurrentContext() == caller);
    }
    release.release();
    worker.join();
    retained.collect();
    CHECK(cached_destroyed == owner && borrowed_destroyed == owner);
    {
        const hyprimate::gl::ScopedEglContext verifyOwner(target);
        CHECK(verifyOwner);
        if (verifyOwner) {
            CHECK(!glIsBuffer(cached_name) && !glIsBuffer(borrowed_name));
            CHECK(glIsBuffer(owner_buffer));
        }
    }
    CHECK(eglGetCurrentContext() == caller);
    CHECK(glIsBuffer(secondCaller) && glIsBuffer(thirdCaller));
    glDeleteBuffers(1, &secondCaller);
    glDeleteBuffers(1, &thirdCaller);

    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) return 1;
    CHECK(!callerId.current() && !target.current());
    CHECK(classify_context_owner(callerId, {}, false) == ContextOwnerState::Unavailable);
    CHECK(classify_context_owner({}, {}, false) == ContextOwnerState::Unavailable);
    {
        const hyprimate::gl::ScopedEglContext retry(target);
        if (!retry) return 1;
        CHECK(glIsBuffer(owner_buffer));
        glDeleteBuffers(1, &owner_buffer);
        CHECK(!glIsBuffer(owner_buffer));
    }
    CHECK(eglGetCurrentContext() == EGL_NO_CONTEXT);
    if (!eglMakeCurrent(display, draw, draw, caller)) return 1;
    CHECK(glIsBuffer(callerBuffer));
    glDeleteBuffers(1, &callerBuffer);
    eglDestroySurface(display, read);
    eglDestroyContext(display, owner);
    // Destroy an offscreen context while a cached texture is still referenced,
    // then replace its backend with a distinct unshared context. This is EGL
    // context recreation, not a graphics-reset or compositor-loss witness.
    const EGLContext oldContext = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs.data());
    const EGLContext replacement = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs.data());
    if (oldContext == EGL_NO_CONTEXT || replacement == EGL_NO_CONTEXT) return 1;
    {
        using namespace sheet_shade_test;
        Anchors anchors;
        Cache cache;
        unsigned uploads = 0, stale_deletes = 0;
        const auto create = [&](std::uint8_t *pixels, int width) {
            auto texture = makeShared<Texture>();
            glGenTextures(1, &texture->m_tex_id);
            glBindTexture(GL_TEXTURE_2D, texture->m_tex_id);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            ++uploads;
            return texture;
        };
        const auto retain = [&](SP<Texture> texture) {
            sheet_shade_test::Owner resource_owner;
            if (!resource_owner.ensure_current()) return SP<Texture>{};
            anchors.keep(texture, resource_owner);
            return texture;
        };
        const auto retire = [&](const SP<Texture> &texture, const Current &current) {
            return anchors.disarm_replaced(
                texture, current, [](Texture &stale) { stale.m_tex_id = 0; });
        };
        if (!eglMakeCurrent(display, draw, draw, oldContext)) return 1;
        backend = {display, oldContext};
        auto old = cache.texture(create, retain, retire);
        if (!old) return 1;
        old->delete_calls = &stale_deletes;
        const GLuint oldName = old->m_tex_id;
        CHECK(oldName != 0 && uploads == 1);
        if (!eglMakeCurrent(display, draw, draw, replacement)) return 1;
        CHECK(eglDestroyContext(display, oldContext));
        backend = {display, replacement};
        GLuint sentinel = 0;
        glGenTextures(1, &sentinel);
        glBindTexture(GL_TEXTURE_2D, sentinel);
        const std::array<unsigned char, 4> expected{23, 67, 111, 255};
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, expected.data());
        auto fresh = cache.texture(create, retain, retire);
        CHECK(fresh && fresh != old && old->m_tex_id == 0 && uploads == 2);
        if (fresh) {
            CHECK(
                (pixel(fresh->m_tex_id, 255) == std::array<unsigned char, 4>{115, 115, 115, 115}));
            CHECK(cache.texture(create, retain, retire) == fresh && uploads == 2);
        }
        old.reset();
        anchors.collect();
        CHECK(stale_deletes == 0);
        CHECK(glIsTexture(sentinel));
        CHECK(pixel(sentinel, 0) == expected);
        glDeleteTextures(1, &sentinel);
        fresh.reset();
    }
    if (!eglMakeCurrent(display, draw, draw, caller)) return 1;
    CHECK(eglDestroyContext(display, replacement));
    return g_failures ? 1 : 0;
}

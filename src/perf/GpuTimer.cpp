#include <array>
#include <cstring>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>

#include "GpuTimer.hpp"
#include "gl/EglContext.hpp"

namespace hyprimate::perf {
    namespace {
        constexpr unsigned CONTEXTS = 4;
        constexpr unsigned QUERIES = 128;
        enum class Stage { Free, Active, Pending };
        struct Slot {
            GLuint query = 0;
            Key key{};
            std::uint64_t session = 0;
            std::uint64_t token = 0, frame_token = 0;
            Stage stage = Stage::Free;
            bool invalid = false;
            bool abandoned = false;
            bool used = false;
        };
        struct Context {
            gl::EglContextId owner;
            // Lifetime witness, paired with slots[0] being a live query: a sync
            // alone can alias after an EGLContext handle is recycled on NVIDIA,
            // while slot 0 permanently holds this Context's first issued name.
            GLsync witness = nullptr;
            bool discovered = false;
            bool supported = false;
            PFNGLGENQUERIESEXTPROC gen = nullptr;
            PFNGLDELETEQUERIESEXTPROC erase = nullptr;
            PFNGLBEGINQUERYEXTPROC begin = nullptr;
            PFNGLENDQUERYEXTPROC end = nullptr;
            PFNGLGETQUERYIVEXTPROC target = nullptr;
            PFNGLGETQUERYOBJECTUIVEXTPROC available = nullptr;
            PFNGLGETQUERYOBJECTUI64VEXTPROC result = nullptr;
            std::array<Slot, QUERIES> slots{};
        };
        std::array<Context, CONTEXTS> contexts;
        std::uint64_t next_token = 0;
        // Disjoint reporting is latched per generation. Cache the latest non-disjoint
        // status to suppress duplicate writes without losing status after context changes.
        std::uint64_t disjoint_generation = 0;
        bool disjoint_reported = false;
        std::uint64_t status_generation = 0;
        GpuStatus last_status = GpuStatus::NoContext;
        bool has_status = false;

        bool extension(const char *list, const char *name) noexcept {
            if (!list) return false;
            const auto length = std::strlen(name);
            for (const char *p = list; (p = std::strstr(p, name)); p += length)
                if ((p == list || p[-1] == ' ') && (p[length] == ' ' || !p[length])) return true;
            return false;
        }

        void report_status(std::uint64_t session, GpuStatus value) noexcept {
            if (value == GpuStatus::Disjoint) {
                disjoint_generation = session;
                disjoint_reported = true;
                gpu_status(session, value);  // Each event contributes to the report count.
                return;
            }
            if (disjoint_reported && session == disjoint_generation)
                return;  // Preserve Disjoint for the affected generation.
            if (has_status && status_generation == session && last_status == value) return;
            gpu_status(session, value);
            status_generation = session;
            last_status = value;
            has_status = true;
        }

        void forget(Context &context) noexcept {
            for (const auto &slot : context.slots) {
                if (slot.stage == Stage::Free) continue;
                gpu_dropped(slot.session);
                frame_gpu_finish(slot.frame_token, slot.session, false, 0);
            }
            // Never delete names after losing their context lifetime witness.
            context = {};
        }

        // Reclaim a slot only when its context is proven gone: binding it fails with
        // EGL_BAD_CONTEXT, or it binds but its lifetime witness is no longer a sync there.
        // Temporary failures (another thread owns the context) retain the slot and its
        // query names untouched.
        bool reclaim_dead(Context &context) noexcept {
            if (!context.owner.valid()) return true;
            const gl::ScopedEglContext enter(context.owner);
            if (!enter) {
                if (enter.error() != EGL_BAD_CONTEXT) return false;
                forget(context);
                return true;
            }
            if (context.witness && !glIsSync(context.witness)) {
                forget(context);
                return true;
            }
            const auto &witness = context.slots[0];
            if (witness.used && !glIsQuery(witness.query)) {
                forget(context);
                return true;
            }
            return false;
        }

        Context *current(std::uint64_t session) noexcept {
            const gl::EglContextId id{eglGetCurrentDisplay(), eglGetCurrentContext()};
            if (!id.valid() || eglQueryAPI() != EGL_OPENGL_ES_API) {
                report_status(session, GpuStatus::NoContext);
                return nullptr;
            }
            Context *empty = nullptr;
            for (auto &context : contexts) {
                if (context.owner == id) {
                    const auto &witness = context.slots[0];
                    if ((!context.witness || glIsSync(context.witness)) &&
                        (!witness.used || glIsQuery(witness.query)))
                        return &context;
                    forget(context);
                }
                if (!context.owner.valid() && !empty) empty = &context;
            }
            if (!empty) {
                for (auto &context : contexts) {
                    if (!context.owner.valid() || context.owner == id) continue;
                    if (reclaim_dead(context)) {
                        empty = &context;
                        break;
                    }
                }
            }
            if (!empty) {
                gpu_dropped(session);
                return nullptr;
            }
            empty->owner = id;
            return empty;
        }

        bool discover(Context &context, std::uint64_t session) noexcept {
            if (!context.discovered) {
                context.discovered = true;
                const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
                const auto *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
                // The compositor is GLES3; the lifetime witness also needs GLES3 sync objects.
                if (version && std::strstr(version, "OpenGL ES 3.") &&
                    extension(extensions, "GL_EXT_disjoint_timer_query")) {
#define LOAD(member, type, name) context.member = reinterpret_cast<type>(eglGetProcAddress(name))
                    LOAD(gen, PFNGLGENQUERIESEXTPROC, "glGenQueriesEXT");
                    LOAD(erase, PFNGLDELETEQUERIESEXTPROC, "glDeleteQueriesEXT");
                    LOAD(begin, PFNGLBEGINQUERYEXTPROC, "glBeginQueryEXT");
                    LOAD(end, PFNGLENDQUERYEXTPROC, "glEndQueryEXT");
                    LOAD(target, PFNGLGETQUERYIVEXTPROC, "glGetQueryivEXT");
                    LOAD(available, PFNGLGETQUERYOBJECTUIVEXTPROC, "glGetQueryObjectuivEXT");
                    LOAD(result, PFNGLGETQUERYOBJECTUI64VEXTPROC, "glGetQueryObjectui64vEXT");
#undef LOAD
                    if (context.gen && context.erase && context.begin && context.end &&
                        context.target && context.available && context.result) {
                        GLint bits = 0;
                        context.target(GL_TIME_ELAPSED_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
                        if (bits > 0) {
                            context.witness = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                            context.supported = context.witness != nullptr;
                        }
                    }
                }
            }
            report_status(
                session, context.supported ? GpuStatus::Available : GpuStatus::Unsupported);
            return context.supported;
        }

        bool disjoint(Context &context, std::uint64_t session) noexcept {
            GLint value = 0;
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &value);
            if (!value) return false;
            report_status(session, GpuStatus::Disjoint);
            for (auto &slot : context.slots) {
                if (slot.stage == Stage::Active) slot.invalid = true;
                if (slot.stage == Stage::Pending) {
                    gpu_dropped(slot.session);
                    frame_gpu_finish(slot.frame_token, slot.session, false, 0);
                    slot.stage = Stage::Free;
                }
            }
            return true;
        }

        void retire_abandoned(Context &context) noexcept {
            GLint active = 0;
            context.target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
            for (auto &slot : context.slots) {
                if (slot.stage != Stage::Active || !slot.abandoned) continue;
                if (static_cast<GLuint>(active) == slot.query) {
                    context.end(GL_TIME_ELAPSED_EXT);
                    active = 0;
                }
                gpu_dropped(slot.session);
                frame_gpu_finish(slot.frame_token, slot.session, false, 0);
                slot.stage = Stage::Free;
            }
        }
        bool foreign_query(Context &context) noexcept {
            GLint active = 0;
            context.target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
            if (!active) return false;
            for (const auto &slot : context.slots)
                if (slot.stage == Stage::Active && slot.query == static_cast<GLuint>(active))
                    return false;
            // A caller may consume the read-to-clear disjoint flag while its query
            // runs. Our outstanding epoch can no longer be certified afterwards.
            for (auto &slot : context.slots) {
                if (slot.stage == Stage::Active) slot.invalid = true;
                if (slot.stage != Stage::Pending) continue;
                gpu_dropped(slot.session);
                frame_gpu_finish(slot.frame_token, slot.session, false, 0);
                slot.stage = Stage::Free;
            }
            return true;
        }

        void poll(Context &context, std::uint64_t session) noexcept {
            if (foreign_query(context)) return;
            if (disjoint(context, session)) return;
            struct Ready {
                Slot *slot;
                GLuint64 ns;
            };
            std::array<Ready, QUERIES> ready{};
            unsigned count = 0;
            for (auto &slot : context.slots) {
                if (slot.stage != Stage::Pending) continue;
                if (slot.session != session || !enabled()) {
                    gpu_dropped(slot.session);
                    frame_gpu_finish(slot.frame_token, slot.session, false, 0);
                    slot.stage = Stage::Free;
                    continue;
                }
                GLuint available = GL_FALSE;
                context.available(slot.query, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
                if (!available) continue;
                GLuint64 ns = 0;
                context.result(slot.query, GL_QUERY_RESULT_EXT, &ns);
                ready[count++] = {&slot, ns};
            }
            // A disjoint between the first check and result retrieval invalidates the
            // entire outstanding epoch, including samples that were not yet available.
            if (disjoint(context, session)) return;
            for (unsigned i = 0; i < count; ++i) {
                gpu_sample(ready[i].slot->key, ready[i].slot->session, ready[i].ns);
                frame_gpu_finish(
                    ready[i].slot->frame_token, ready[i].slot->session, true, ready[i].ns);
                ready[i].slot->stage = Stage::Free;
            }
        }
    }  // namespace

    GpuScope::GpuScope(Key key, std::uint64_t frame_token, std::uint64_t frame_session) noexcept {
        if (!enabled()) return;  // No allocation, clock, EGL or GL call on the disabled path.
        const auto session = generation();
        m_session = session;
        m_frame_token = frame_session == session ? frame_token : 0;
        frame_gpu_begin(m_frame_token, session);
        auto *context = current(session);
        if (!context || !discover(*context, session)) return;
        retire_abandoned(*context);
        GLint caller = 0;
        context->target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &caller);
        if (caller) {
            (void)foreign_query(*context);
            gpu_dropped(session);
            return;
        }
        poll(*context, session);
        for (unsigned i = 0; i < QUERIES; ++i) {
            auto &slot = context->slots[i];
            if (slot.stage != Stage::Free) continue;
            if (!slot.query) context->gen(1, &slot.query);
            if (!slot.query) {
                gpu_dropped(session);
                return;
            }
            slot.key = key;
            slot.session = session;
            slot.frame_token = m_frame_token;
            m_frame_token = 0;
            slot.token = ++next_token;
            if (!slot.token) slot.token = ++next_token;
            slot.invalid = false;
            slot.abandoned = false;
            // Slot 0 was already paired with the sync witness in current(); validate
            // only the other reused candidates here.
            if (i != 0 && slot.used && !glIsQuery(slot.query)) {
                slot.query = 0;
                slot.used = false;
                context->gen(1, &slot.query);
                if (!slot.query) {
                    gpu_dropped(session);
                    frame_gpu_finish(slot.frame_token, slot.session, false, 0);
                    slot.stage = Stage::Free;
                    return;
                }
            }
            slot.stage = Stage::Active;
            context->begin(GL_TIME_ELAPSED_EXT, slot.query);
            slot.used = true;
            m_context = static_cast<unsigned>(context - contexts.data());
            m_slot = i;
            m_token = slot.token;
            return;
        }
        gpu_dropped(session);
    }

    GpuScope::~GpuScope() {
        if (!m_token) {
            frame_gpu_finish(m_frame_token, m_session, false, 0);
            return;
        }
        auto &context = contexts[m_context];
        auto &slot = context.slots[m_slot];
        if (slot.token != m_token || slot.stage != Stage::Active) return;
        // Do not change bindings or close an unrelated query when code inside a scope
        // switches context. release_gpu can retire the abandoned query in its owner.
        if (!context.owner.current() || !glIsSync(context.witness)) {
            slot.invalid = true;
            slot.abandoned = true;
            return;
        }
        GLint active = 0;
        context.target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
        if (static_cast<GLuint>(active) != slot.query) {
            gpu_dropped(slot.session);
            frame_gpu_finish(slot.frame_token, slot.session, false, 0);
            slot.stage = Stage::Free;
            return;
        }
        context.end(GL_TIME_ELAPSED_EXT);
        if (slot.invalid || !enabled() || slot.session != generation()) {
            gpu_dropped(slot.session);
            frame_gpu_finish(slot.frame_token, slot.session, false, 0);
            slot.stage = Stage::Free;
        } else {
            slot.stage = Stage::Pending;
        }
    }

    void poll_gpu() noexcept {
        // Do not discover contexts merely because a disabled frame hook ran.
        const gl::EglContextId id{eglGetCurrentDisplay(), eglGetCurrentContext()};
        if (!id.valid() || eglQueryAPI() != EGL_OPENGL_ES_API) return;
        for (auto &context : contexts) {
            if (!context.owner.valid() || context.owner != id || !context.supported) continue;
            const auto &witness = context.slots[0];
            if (!glIsSync(context.witness) || (witness.used && !glIsQuery(witness.query))) {
                forget(context);
                return;
            }
            poll(context, generation());
            retire_abandoned(context);
            return;
        }
    }

    void release_gpu() noexcept {
        for (auto &context : contexts) {
            if (!context.owner.valid()) continue;
            const gl::ScopedEglContext enter(context.owner);
            // Binding may fail temporarily (for example, another thread owns the
            // context). Retain bounded state for a later cleanup attempt; never
            // delete live query names on a temporary failure. EGL_BAD_CONTEXT
            // proves the owner was destroyed, so its slot is reclaimed here
            // without touching GL names that died with the context.
            if (!enter) {
                if (enter.error() == EGL_BAD_CONTEXT) forget(context);
                continue;
            }
            const auto &witness = context.slots[0];
            if (context.witness && glIsSync(context.witness) &&
                (!witness.used || glIsQuery(witness.query))) {
                GLint active = 0;
                context.target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
                for (const auto &slot : context.slots) {
                    if (!slot.query) continue;
                    if (static_cast<GLuint>(active) == slot.query) {
                        context.end(GL_TIME_ELAPSED_EXT);
                        active = 0;
                    }
                    context.erase(1, &slot.query);
                }
                glDeleteSync(context.witness);
            }
            forget(context);
        }
    }
}  // namespace hyprimate::perf

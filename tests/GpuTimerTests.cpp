// Build this executable with src/perf/GpuTimer.cpp, EGL and GLESv2, not
// hyprimate-core: this recording sink isolates session attribution while all
// query execution, availability, nesting and context handling use real GLES.
#include <array>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <thread>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include "GlHarness.hpp"
#include "perf/GpuTimer.hpp"

namespace {
    bool collecting = false;
    std::uint64_t session = 1;
    unsigned samples = 0;
    unsigned drops = 0;
    unsigned stale = 0;
    unsigned disjoint_reads = 0;
    unsigned disjoint_events = 0;
    bool force_disjoint_read = false;
    hyprimate::perf::GpuStatus status = hyprimate::perf::GpuStatus::NoContext;
    constexpr hyprimate::perf::Key KEY{hyprimate::perf::Domain::Window, "test", "draw"};
    int failures = 0;
#define CHECK(expression)                                                         \
    do {                                                                          \
        if (!(expression)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            ++failures;                                                           \
        }                                                                         \
    } while (false)
    void draw() {
        hyprimate::perf::GpuScope scope(KEY);
        glClearColor(0.1F, 0.2F, 0.3F, 1.F);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    void drain_impl(unsigned expected, int line) {
        // Only the test yields between nonblocking polls. Production never waits.
        glFlush();
        const auto drops_before = drops;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (samples < expected && std::chrono::steady_clock::now() < deadline) {
            hyprimate::perf::poll_gpu();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (samples < expected) {
            // Distinguish discarded samples from results that never became available.
            std::fprintf(stderr,
                "drain timeout at line %d: samples=%u expected=%u drops=+%u status=%d "
                "disjoint_reads=%u disjoint_events=%u stale=%u\n",
                line,
                samples,
                expected,
                drops - drops_before,
                static_cast<int>(status),
                disjoint_reads,
                disjoint_events,
                stale);
        }
        CHECK(samples >= expected);
    }
#define drain(expected) drain_impl((expected), __LINE__)
}  // namespace

namespace hyprimate::perf {
    bool enabled() noexcept {
        return collecting;
    }
    std::uint64_t generation() noexcept {
        return session;
    }
    void frame_gpu_begin(std::uint64_t, std::uint64_t) noexcept {
    }
    void frame_gpu_finish(std::uint64_t, std::uint64_t, bool, std::uint64_t) noexcept {
    }
    void gpu_sample(Key key, std::uint64_t origin, std::uint64_t) noexcept {
        if (origin != session || !collecting) {
            ++stale;
            return;
        }
        CHECK(key.domain == KEY.domain && key.style == KEY.style && key.operation == KEY.operation);
        ++samples;
    }
    void gpu_dropped(std::uint64_t origin) noexcept {
        if (origin == session) ++drops;
    }
    void gpu_status(std::uint64_t origin, GpuStatus value) noexcept {
        if (origin != session) return;
        status = value;
        if (value == GpuStatus::Disjoint) ++disjoint_events;
    }
}  // namespace hyprimate::perf

// Link this test with -Wl,--wrap=glGetIntegerv. The wrapper counts disjoint
// reads and, only while force_disjoint_read is armed, reports one disjoint
// flag value so the Disjoint-preservation regression is deterministic; query
// execution and results always come from the real driver.
extern "C" void __real_glGetIntegerv(GLenum pname, GLint *value);
extern "C" void __wrap_glGetIntegerv(GLenum pname, GLint *value) {
    __real_glGetIntegerv(pname, value);
    if (pname == GL_GPU_DISJOINT_EXT) {
        ++disjoint_reads;
        if (force_disjoint_read) {
            force_disjoint_read = false;
            *value = 1;
        }
    }
}

int main() {
    using namespace hyprimate::perf;
    // This must not require an EGL context or change support status.
    {
        GpuScope disabled(KEY);
    }
    CHECK(status == GpuStatus::NoContext);
    collecting = true;
    {
        GpuScope absent(KEY);
    }
    CHECK(status == GpuStatus::NoContext);
    gl_harness::CContext fixture(32, 32);
    if (!fixture.valid()) return 1;
    draw();
    if (status == GpuStatus::Unsupported) {
        std::fputs("SKIP: GL_EXT_disjoint_timer_query elapsed counters unavailable\n", stderr);
        release_gpu();
        return 77;
    }
    CHECK(status == GpuStatus::Available || status == GpuStatus::Disjoint);
    // Repeated polling exercises the pending path without reading unavailable results.
    poll_gpu();
    if (status == GpuStatus::Disjoint) draw();
    drain(1);

    const auto gen = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
    const auto begin =
        reinterpret_cast<PFNGLBEGINQUERYEXTPROC>(eglGetProcAddress("glBeginQueryEXT"));
    const auto end = reinterpret_cast<PFNGLENDQUERYEXTPROC>(eglGetProcAddress("glEndQueryEXT"));
    const auto target =
        reinterpret_cast<PFNGLGETQUERYIVEXTPROC>(eglGetProcAddress("glGetQueryivEXT"));
    const auto erase =
        reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
    draw();  // Leave one own sample pending before a foreign elapsed query starts.
    GLuint caller = 0;
    gen(1, &caller);
    begin(GL_TIME_ELAPSED_EXT, caller);
    const auto before_drops = drops;
    const auto before_disjoint_reads = disjoint_reads;
    poll_gpu();
    CHECK(drops == before_drops + 1);
    CHECK(disjoint_reads == before_disjoint_reads);
    draw();
    poll_gpu();
    GLint active = 0;
    target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
    CHECK(static_cast<GLuint>(active) == caller);
    CHECK(drops == before_drops + 2);  // Skipped scope plus invalidated pending sample.
    CHECK(disjoint_reads == before_disjoint_reads);
    // Cleanup must leave the caller's active query untouched as well.
    release_gpu();
    target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
    CHECK(static_cast<GLuint>(active) == caller);
    end(GL_TIME_ELAPSED_EXT);
    erase(1, &caller);

    const auto before_nested = drops;
    {
        GpuScope outer(KEY);
        GpuScope inner(KEY);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    CHECK(drops == before_nested + 1);
    drain(samples + 1);

    // Generation changes must reject an outstanding old-session result, even if
    // availability becomes true during the following poll.
    draw();
    const auto before_reset = samples;
    ++session;
    poll_gpu();
    CHECK(samples == before_reset);
    CHECK(stale == 0);
    draw();
    drain(before_reset + 1);
    // Also reset while an elapsed query is still active.
    {
        GpuScope old(KEY);
        ++session;
        glClear(GL_COLOR_BUFFER_BIT);
    }
    target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
    CHECK(active == 0);
    // Abandoning a scope in another context must neither end that context's
    // query nor leave our original elapsed target permanently occupied.
    const EGLDisplay display = eglGetCurrentDisplay();
    const EGLContext original = eglGetCurrentContext();
    const EGLSurface surface = eglGetCurrentSurface(EGL_DRAW);
    EGLint config_id = 0, count = 0;
    EGLConfig config{};
    CHECK(eglQueryContext(display, original, EGL_CONFIG_ID, &config_id));
    const EGLint filter[]{EGL_CONFIG_ID, config_id, EGL_NONE};
    CHECK(eglChooseConfig(display, filter, &config, 1, &count) && count == 1);
    const EGLint attributes[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLContext alternate = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    CHECK(alternate != EGL_NO_CONTEXT);
    if (alternate != EGL_NO_CONTEXT) {
        GLuint alternate_query = 0;
        {
            GpuScope abandoned(KEY);
            CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, alternate));
            gen(1, &alternate_query);
            begin(GL_TIME_ELAPSED_EXT, alternate_query);
        }
        target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
        CHECK(static_cast<GLuint>(active) == alternate_query);
        end(GL_TIME_ELAPSED_EXT);
        erase(1, &alternate_query);
        // Establish independently owned timer resources in the alternate context.
        GLuint owned_query = 0;
        {
            GpuScope owned(KEY);
            target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
            owned_query = static_cast<GLuint>(active);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        CHECK(eglMakeCurrent(display, surface, surface, original));
        poll_gpu();
        target(GL_TIME_ELAPSED_EXT, GL_CURRENT_QUERY_EXT, &active);
        CHECK(active == 0);
        draw();
        drain(samples + 1);
        std::binary_semaphore occupied(0), relinquish(0);
        bool worker_bound = false, retained = false;
        std::thread worker([&] {
            worker_bound =
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, alternate) == EGL_TRUE;
            occupied.release();
            relinquish.acquire();
            if (worker_bound) {
                retained = glIsQuery(owned_query) == GL_TRUE;
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            eglReleaseThread();
        });
        occupied.acquire();
        CHECK(worker_bound);
        release_gpu();  // Alternate is busy: its slots must survive for retry.
        relinquish.release();
        worker.join();
        CHECK(retained);
        release_gpu();  // Now alternate can be rebound and safely retired.
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, alternate));
        CHECK(glIsQuery(owned_query) == GL_FALSE);
        CHECK(eglMakeCurrent(display, surface, surface, original));
        CHECK(eglGetCurrentContext() == original);
        CHECK(eglGetCurrentSurface(EGL_DRAW) == surface);
        CHECK(eglDestroyContext(display, alternate));
    }
    // Disjoint regression: one forced disjoint read must stay latched for this
    // generation; the next scope's discovery must not overwrite it with
    // Available, while the following generation reports afresh.
    {
        const auto before_disjoint = samples;
        force_disjoint_read = true;
        draw();
        CHECK(status == GpuStatus::Disjoint);
        CHECK(!force_disjoint_read);
        draw();
        CHECK(status == GpuStatus::Disjoint);
        drain(before_disjoint + 2);
        ++session;
        status = GpuStatus::NoContext;
        draw();
        CHECK(status == GpuStatus::Available || status == GpuStatus::Disjoint);
        drain(samples + 1);
    }
    // Status-transition regression: losing the context must not strand the generation
    // at NoContext after re-entering the already-discovered context, and repeated
    // disjoint events in one generation must each be counted.
    if (status == GpuStatus::Available) {
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
        draw();
        CHECK(status == GpuStatus::NoContext);
        CHECK(eglMakeCurrent(display, surface, surface, original));
        draw();
        CHECK(status == GpuStatus::Available || status == GpuStatus::Disjoint);
        if (status == GpuStatus::Available) {
            disjoint_events = 0;
            force_disjoint_read = true;
            draw();
            CHECK(status == GpuStatus::Disjoint);
            CHECK(disjoint_events == 1);
            force_disjoint_read = true;
            draw();
            CHECK(status == GpuStatus::Disjoint);
            CHECK(disjoint_events == 2);
        }
    }
    // Lost-context regression: fill every bounded slot, destroy the alternates
    // without release_gpu, and a fresh context must reclaim a proven-dead slot
    // (EGL_BAD_CONTEXT, or a recycled handle whose witness is lost) instead of
    // dropping scopes forever. release_gpu must reclaim the same way.
    {
        EGLint lost_config_id = 0, lost_count = 0;
        EGLConfig lost_config{};
        CHECK(eglQueryContext(display, original, EGL_CONFIG_ID, &lost_config_id));
        const EGLint lost_filter[]{EGL_CONFIG_ID, lost_config_id, EGL_NONE};
        CHECK(
            eglChooseConfig(display, lost_filter, &lost_config, 1, &lost_count) && lost_count == 1);
        const EGLint lost_attributes[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        const EGLint pbuffer_attributes[]{EGL_WIDTH, 32, EGL_HEIGHT, 32, EGL_NONE};
        std::array<EGLContext, 3> alternates{EGL_NO_CONTEXT, EGL_NO_CONTEXT, EGL_NO_CONTEXT};
        for (auto &alternate_context : alternates) {
            alternate_context =
                eglCreateContext(display, lost_config, EGL_NO_CONTEXT, lost_attributes);
            CHECK(alternate_context != EGL_NO_CONTEXT);
            if (alternate_context == EGL_NO_CONTEXT) continue;
            CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, alternate_context));
            draw();
        }
        // Original plus three alternates now occupy all four bounded slots.
        CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
        for (const auto alternate_context : alternates) {
            if (alternate_context == EGL_NO_CONTEXT) continue;
            CHECK(eglDestroyContext(display, alternate_context));
        }
        const EGLContext replacement =
            eglCreateContext(display, lost_config, EGL_NO_CONTEXT, lost_attributes);
        CHECK(replacement != EGL_NO_CONTEXT);
        if (replacement != EGL_NO_CONTEXT) {
            const EGLSurface replacement_surface =
                eglCreatePbufferSurface(display, lost_config, pbuffer_attributes);
            CHECK(replacement_surface != EGL_NO_SURFACE);
            CHECK(eglMakeCurrent(display, replacement_surface, replacement_surface, replacement));
            const auto before_replacement = samples;
            draw();
            drain(before_replacement + 1);
            CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
            CHECK(eglDestroySurface(display, replacement_surface));
            CHECK(eglDestroyContext(display, replacement));
        }
        CHECK(eglMakeCurrent(display, surface, surface, original));
        // release_gpu reclaims the remaining dead slots the same way: afterwards
        // two fresh contexts in sequence must both get slots and deliver samples.
        release_gpu();
        for (unsigned i = 0; i < 2; ++i) {
            const EGLContext fresh =
                eglCreateContext(display, lost_config, EGL_NO_CONTEXT, lost_attributes);
            CHECK(fresh != EGL_NO_CONTEXT);
            if (fresh == EGL_NO_CONTEXT) continue;
            const EGLSurface fresh_surface =
                eglCreatePbufferSurface(display, lost_config, pbuffer_attributes);
            CHECK(fresh_surface != EGL_NO_SURFACE);
            CHECK(eglMakeCurrent(display, fresh_surface, fresh_surface, fresh));
            const auto before_fresh = samples;
            draw();
            drain(before_fresh + 1);
            CHECK(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
            CHECK(eglDestroySurface(display, fresh_surface));
            CHECK(eglDestroyContext(display, fresh));
        }
        CHECK(eglMakeCurrent(display, surface, surface, original));
        CHECK(eglGetCurrentContext() == original);
    }
    collecting = false;
    poll_gpu();
    CHECK(stale == 0);
    release_gpu();
    CHECK(glGetError() == GL_NO_ERROR);  // Test-only: production never consumes GL errors.
    return failures ? 1 : 0;
}

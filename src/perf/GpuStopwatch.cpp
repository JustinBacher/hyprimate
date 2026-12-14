#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>

#include "gl/EglContext.hpp"
#include "perf/GpuStopwatch.hpp"
#include "perf/LiveProfiler.hpp"

namespace hyprimate::perf {
    namespace {
        // Context and slot tables are fixed-capacity; per-series sample buffers are
        // allocated lazily on first use (see Series), so idle diagnostics reserve no
        // sample storage. Allocation uses nothrow new: failure is counted as dropped
        // samples, never termination, keeping the noexcept paths safe.
        constexpr std::size_t CONTEXTS = 4;
        constexpr std::size_t SLOTS = 64;
        constexpr std::size_t SERIES = 64;
        constexpr std::size_t SAMPLES = 4096;
        constexpr std::size_t LABEL_CHARS = 64;  // Including NUL; project labels fit.

        struct Slot {
            GLuint begin = 0;
            GLuint end = 0;
            int series = -1;
            std::uint64_t token = 0;
            std::uint64_t epoch = 0;
            enum class Stage : std::uint8_t { Free, Open, Pending } stage = Stage::Free;
        };

        // Labels are owned by value in bounded interned storage; sample buffers are
        // allocated lazily on first use, so idle diagnostics do not reserve samples.
        struct Series {
            std::array<char, LABEL_CHARS> label{};
            std::unique_ptr<std::array<std::uint32_t, SAMPLES>> ns;
            std::uint64_t dropped = 0;
            std::uint32_t count = 0;
            bool used = false;
        };

        struct ContextState {
            gl::EglContextId owner;
            // A lifetime witness, as in GpuTimer: sync handles do not routinely collide
            // between independent GL object namespaces the way numeric query names can.
            GLsync witness = nullptr;
            bool discovered = false;
            bool supported = false;
            PFNGLGENQUERIESEXTPROC gen = nullptr;
            PFNGLDELETEQUERIESEXTPROC erase = nullptr;
            PFNGLQUERYCOUNTEREXTPROC counter = nullptr;
            PFNGLGETQUERYOBJECTUIVEXTPROC available = nullptr;
            PFNGLGETQUERYOBJECTUI64VEXTPROC result = nullptr;
            std::array<Slot, SLOTS> slots{};
        };

        struct State {
            std::array<ContextState, CONTEXTS> contexts{};
            std::array<Series, SERIES> series{};
            std::uint64_t next_token = 0;
        };

        State g_state;

        bool extension(const char *list, const char *name) noexcept {
            if (!list) return false;
            const auto length = std::strlen(name);
            for (const char *p = list; (p = std::strstr(p, name)); p += length)
                if ((p == list || p[-1] == ' ') && (p[length] == ' ' || !p[length])) return true;
            return false;
        }

        int series_for(State &state, const char *label) noexcept {
            const std::size_t length = label ? std::strlen(label) : 0;
            if (!label || length >= LABEL_CHARS) return -1;
            for (std::size_t i = 0; i < state.series.size(); ++i) {
                const auto &series = state.series[i];
                if (series.used && std::strcmp(series.label.data(), label) == 0)
                    return static_cast<int>(i);
            }
            for (std::size_t i = 0; i < state.series.size(); ++i) {
                auto &entry = state.series[i];
                if (!entry.used) {
                    std::memcpy(entry.label.data(), label, length + 1);
                    entry.used = true;
                    return static_cast<int>(i);
                }
            }
            return -1;
        }

        // The first matching label lazily reserves its sample buffer. Allocation failure
        // is reported by the caller as a dropped sample.
        bool ensure_samples(Series &series) noexcept {
            if (series.ns) return true;
            series.ns.reset(new (std::nothrow) std::array<std::uint32_t, SAMPLES>{});
            return static_cast<bool>(series.ns);
        }

        // The owning context is gone (or its witness was): abandon query names without
        // deleting them in a context they do not belong to, and count the lost samples.
        void forget_context(State &state, ContextState &context) noexcept {
            for (const auto &slot : context.slots) {
                if (slot.stage == Slot::Stage::Free || slot.series < 0) continue;
                ++state.series[static_cast<std::size_t>(slot.series)].dropped;
            }
            context = {};
        }

        // Reclaim only when proven gone: EGL_BAD_CONTEXT on bind, or a bound context whose
        // lifetime witness is no longer a sync there. Temporary bind failures retain.
        bool reclaim_dead(State &state, ContextState &context) noexcept {
            if (!context.owner.valid()) return true;
            const gl::ScopedEglContext enter(context.owner);
            if (!enter) {
                if (enter.error() != EGL_BAD_CONTEXT) return false;
                forget_context(state, context);
                return true;
            }
            if (context.witness && !glIsSync(context.witness)) {
                forget_context(state, context);
                return true;
            }
            return false;
        }

        ContextState *context_for_current(State &state) noexcept {
            const gl::EglContextId id{eglGetCurrentDisplay(), eglGetCurrentContext()};
            if (!id.valid() || eglQueryAPI() != EGL_OPENGL_ES_API) return nullptr;
            ContextState *empty = nullptr;
            for (auto &context : state.contexts) {
                if (context.owner == id) {
                    if (!context.witness || glIsSync(context.witness)) return &context;
                    forget_context(state, context);
                }
                if (!context.owner.valid() && !empty) empty = &context;
            }
            if (!empty) {
                for (auto &context : state.contexts) {
                    if (!context.owner.valid() || context.owner == id) continue;
                    if (reclaim_dead(state, context)) {
                        empty = &context;
                        break;
                    }
                }
            }
            if (!empty) return nullptr;
            empty->owner = id;
            return empty;
        }

        ContextState *find_current(State &state) noexcept {
            const gl::EglContextId id{eglGetCurrentDisplay(), eglGetCurrentContext()};
            if (!id.current()) return nullptr;
            for (auto &context : state.contexts) {
                if (context.owner != id) continue;
                if (context.witness && !glIsSync(context.witness)) {
                    forget_context(state, context);
                    return nullptr;
                }
                return &context;
            }
            return nullptr;
        }

        bool discover(ContextState &context) noexcept {
            if (context.discovered) return context.supported;
            context.discovered = true;
            const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
            const auto *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
            // The lifetime witness needs GLES3 sync objects, as in GpuTimer.
            if (version && std::strstr(version, "OpenGL ES 3.") &&
                extension(extensions, "GL_EXT_disjoint_timer_query")) {
#define LOAD(member, type, name) context.member = reinterpret_cast<type>(eglGetProcAddress(name))
                LOAD(gen, PFNGLGENQUERIESEXTPROC, "glGenQueriesEXT");
                LOAD(erase, PFNGLDELETEQUERIESEXTPROC, "glDeleteQueriesEXT");
                LOAD(counter, PFNGLQUERYCOUNTEREXTPROC, "glQueryCounterEXT");
                LOAD(available, PFNGLGETQUERYOBJECTUIVEXTPROC, "glGetQueryObjectuivEXT");
                LOAD(result, PFNGLGETQUERYOBJECTUI64VEXTPROC, "glGetQueryObjectui64vEXT");
#undef LOAD
                if (context.gen && context.erase && context.counter && context.available &&
                    context.result) {
                    context.witness = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                    context.supported = context.witness != nullptr;
                }
            }
            return context.supported;
        }

        void poll(State &state, ContextState &context) noexcept {
            for (auto &slot : context.slots) {
                if (slot.stage != Slot::Stage::Pending) continue;
                GLuint ready = 0;
                context.available(slot.end, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
                if (ready == 0U) continue;
                auto &series = state.series[static_cast<std::size_t>(slot.series)];
                if (slot.epoch != gpu_disjoint_epoch()) {
                    ++series.dropped;
                } else {
                    GLuint64 begin = 0;
                    GLuint64 end = 0;
                    context.result(slot.begin, GL_QUERY_RESULT_EXT, &begin);
                    context.result(slot.end, GL_QUERY_RESULT_EXT, &end);
                    if (end >= begin) {
                        if (series.ns && series.count < SAMPLES) {
                            (*series.ns)[series.count++] = static_cast<std::uint32_t>(
                                std::min<GLuint64>(end - begin, UINT32_MAX));
                        } else {
                            ++series.dropped;
                        }
                    }
                }
                slot.stage = Slot::Stage::Free;
            }
        }
    }  // namespace

    GpuStopwatch::GpuStopwatch(const char *label) noexcept {
        if (!enabled() || !label) return;
        auto &state = g_state;
        auto *context = context_for_current(state);
        if (!context || !discover(*context)) return;
        poll(state, *context);
        const int series = series_for(state, label);
        if (series < 0) return;  // Label table full: bounded state wins, sample dropped.
        auto &series_state = state.series[static_cast<std::size_t>(series)];
        if (!ensure_samples(series_state)) {
            ++series_state.dropped;
            return;
        }
        for (std::size_t i = 0; i < context->slots.size(); ++i) {
            auto &slot = context->slots[i];
            if (slot.stage != Slot::Stage::Free) continue;
            if (slot.begin == 0U) {
                GLuint names[2] = {0, 0};
                context->gen(2, names);
                if (names[0] == 0U || names[1] == 0U) {
                    if (names[0] != 0U || names[1] != 0U) context->erase(2, names);
                    ++series_state.dropped;
                    return;
                }
                slot.begin = names[0];
                slot.end = names[1];
            }
            slot.series = series;
            slot.epoch = gpu_disjoint_epoch();
            slot.token = ++state.next_token;
            if (!slot.token) slot.token = ++state.next_token;
            slot.stage = Slot::Stage::Open;
            context->counter(slot.begin, GL_TIMESTAMP_EXT);
            m_context = static_cast<int>(context - state.contexts.data());
            m_slot = static_cast<int>(i);
            m_token = slot.token;
            return;
        }
        ++series_state.dropped;
    }

    GpuStopwatch::~GpuStopwatch() {
        if (m_slot < 0 || m_context < 0 || m_token == 0) return;
        auto &state = g_state;
        auto &context = state.contexts[static_cast<std::size_t>(m_context)];
        auto &slot = context.slots[static_cast<std::size_t>(m_slot)];
        if (slot.token != m_token || slot.stage != Slot::Stage::Open) return;
        if (!context.owner.current()) {
            // The scope ended under another binding: timestamping a query name here would
            // hit whichever context is current, so drop the sample. The names stay with
            // their owning slot for reuse when that context is current again.
            if (slot.series >= 0) ++state.series[static_cast<std::size_t>(slot.series)].dropped;
            slot.stage = Slot::Stage::Free;
            return;
        }
        if (!glIsSync(context.witness)) {
            forget_context(state, context);
            return;
        }
        context.counter(slot.end, GL_TIMESTAMP_EXT);
        slot.stage = Slot::Stage::Pending;
    }

    std::string gpu_stopwatch_report() {
        std::string out;
        auto &state = g_state;
        if (auto *context = find_current(state); context && context->supported)
            poll(state, *context);
        std::vector<int> used;
        for (std::size_t i = 0; i < state.series.size(); ++i)
            if (state.series[i].used) used.push_back(static_cast<int>(i));
        std::sort(used.begin(), used.end(), [&state](int left, int right) {
            return std::strcmp(state.series[static_cast<std::size_t>(left)].label.data(),
                       state.series[static_cast<std::size_t>(right)].label.data()) < 0;
        });
        for (const int index : used) {
            const auto &series = state.series[static_cast<std::size_t>(index)];
            std::vector<std::uint32_t> sorted;
            if (series.ns) sorted.assign(series.ns->begin(), series.ns->begin() + series.count);
            std::ranges::sort(sorted);
            const auto AT = [&](double q) {
                return sorted.empty() ? 0.0
                                      : sorted[static_cast<std::size_t>(
                                            q * static_cast<double>(sorted.size() - 1))] /
                                            1000.0;
            };
            double sum = 0;
            for (const auto value : sorted) sum += value;
            char line[256];
            std::snprintf(line,
                sizeof line,
                "gpu-stopwatch %s: n=%zu mean=%.1fus p50=%.1fus p95=%.1fus max=%.1fus "
                "dropped=%llu\n",
                series.label.data(),
                sorted.size(),
                sorted.empty() ? 0.0 : sum / static_cast<double>(sorted.size()) / 1000.0,
                AT(0.5),
                AT(0.95),
                sorted.empty() ? 0.0 : sorted.back() / 1000.0,
                static_cast<unsigned long long>(series.dropped));
            out += line;
        }
        return out;
    }

    void gpu_stopwatch_release() noexcept {
        auto &state = g_state;
        bool retained = false;
        for (auto &context : state.contexts) {
            if (!context.owner.valid()) continue;
            const gl::ScopedEglContext enter(context.owner);
            if (!enter) {
                // EGL_BAD_CONTEXT proves the owner destroyed: reclaim without GL calls.
                // Any other failure (busy on another thread) is temporary: retain the
                // slot and its query names for a later retry.
                if (enter.error() == EGL_BAD_CONTEXT) {
                    forget_context(state, context);
                } else {
                    retained = true;
                }
                continue;
            }
            if (context.witness && glIsSync(context.witness)) {
                if (context.erase) {
                    for (auto &slot : context.slots) {
                        if (slot.begin == 0U) continue;
                        const GLuint names[2] = {slot.begin, slot.end};
                        context.erase(2, names);
                    }
                }
                glDeleteSync(context.witness);
            }
            context = {};
        }
        // Retained slots still reference series indices, so samples survive with them.
        if (!retained) {
            for (auto &series : state.series) {
                series.label.fill(0);
                series.ns.reset();
                series.dropped = 0;
                series.count = 0;
                series.used = false;
            }
        }
    }
}  // namespace hyprimate::perf

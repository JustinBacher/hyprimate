#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <string>
#include <string_view>

#include <aquamarine/output/Output.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include "ContinuationPaintBox.hpp"
#include "HyprContinuationOutputImpl.hpp"
#include "HyprStockContinuationOutput.hpp"
#include "compositors/hyprland/CaptureScope.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/shader/HyprWallpaperSource.hpp"
#include "compositors/hyprland/shader/ShaderWallpaper.hpp"
#include "diagnostics/BurnTailObserver.hpp"

using namespace hyprimate::animation;

#ifdef HYPRIMATE_DIAGNOSTICS
#define STOCK_DENY(reason) \
    std::fprintf(stderr, "[hyprimate] stock continuation denied: %s\n", reason)
#else
#define STOCK_DENY(reason) ((void)0)
#endif

namespace {
    const std::string CONTINUATION_PASS = "hyprimate-continuation";

    bool mirrored(const PHLMONITOR &monitor) noexcept {
        return monitor && (monitor->isMirror() || !monitor->m_mirrors.empty());
    }
    bool copying_or_mirrored(const PHLMONITOR &monitor) noexcept {
        return monitor && (monitor->needsACopyFB() || mirrored(monitor));
    }
    // Only the validated current-output PostWallpaper pass may be copied as
    // part of normal output. live_route still excludes capture re-renders.
    bool observation_blocked(const PHLMONITOR &monitor,
        const hyprimate::shader::ContinuationDeclaration &decl) noexcept {
        return !monitor || mirrored(monitor) ||
               (decl.wallpaper != hyprimate::shader::ContinuationWallpaper::Original &&
                   monitor->needsACopyFB());
    }

#ifdef HYPRIMATE_DIAGNOSTICS
    struct RasterPoolReceipt {
        std::uint64_t output, incarnation, submission, placement, monotonic_ns;
        std::uint32_t width, height;
        bool allocated;
    };
    struct RasterPoolReceipts {
        std::array<RasterPoolReceipt, 256> entries;
        std::size_t count = 0, dropped = 0;
    };
    thread_local RasterPoolReceipts *raster_pool_receipts = nullptr;

    bool raster_pool_detail_enabled() noexcept {
        static const bool ENABLED = [] {
            const char *tail = std::getenv("HYPRIMATE_BURN_TAIL_COST");
            const char *detail = std::getenv("HYPRIMATE_BURN_RASTER_DETAIL");
            return tail && detail && std::strcmp(tail, "1") == 0 && std::strcmp(detail, "1") == 0;
        }();
        return ENABLED;
    }

#endif

    constexpr auto POST = std::uint64_t{1} << static_cast<unsigned>(
                              hyprimate::shader::ContinuationPlacement::PostWindows);
    constexpr auto POST_WALLPAPER = std::uint64_t{1} << static_cast<unsigned>(
                                        hyprimate::shader::ContinuationPlacement::PostWallpaper);

    // Audited Hyprland releases whose stock capture hooks are exact. Every
    // informative field of an entry must match the host: this release
    // implements dirty as GIT_DIRTY != "", which is true for both "clean"
    // and "dirty", so the flag cannot distinguish the audited tree and is
    // not pinned.
    struct AuditedRelease {
        std::string_view hash, tag, branch, message, commits;
    };
    constexpr std::array<AuditedRelease, 1> AUDITED_RELEASES{{
        {"11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947",
            "v0.57.2",
            "v0.57.2",
            "VERSION: bump to 0.57.2",
            "8015"},
    }};

    bool audited_release(const SVersionInfo &version) noexcept {
        for (const auto &release : AUDITED_RELEASES)
            if (version.hash == release.hash && version.tag == release.tag &&
                version.branch == release.branch && version.message == release.message &&
                version.commits == release.commits)
                return true;
        return false;
    }

    // Plugin-owned pass element for a continuation placement.
    // It carries only host-issued identity; every fact is revalidated at execution.
    class CStockPassElement final : public IPassElement {
      public:
        CStockPassElement(CHyprStockContinuationOutput *host,
            std::weak_ptr<int> alive,
            SubmissionWitness witness,
            std::uint64_t token,
            CBox box,
            double scale)
            : m_host(host),
              m_alive(std::move(alive)),
              m_witness(witness),
              m_token(token),
              m_box(box),
              m_scale(scale) {
        }
        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            if (!m_alive.lock() || !m_host) return {};
            m_host->execute_element(m_witness, m_token, ctx, CRegion{m_box});
            return {};
        }
        bool needsLiveBlur(Render::CRenderContext &) override {
            return false;
        }
        bool needsPrecomputeBlur(Render::CRenderContext &) override {
            return false;
        }
        const char *passName() override {
            return CONTINUATION_PASS.c_str();
        }
        ePassElementType type() override {
            return EK_CUSTOM;
        }
        std::optional<CBox> boundingBox(Render::CRenderContext &) override {
            return m_box.copy().scale(1.0 / m_scale).round();
        }
        CRegion opaqueRegion(Render::CRenderContext &) override {
            return {};
        }

      private:
        CHyprStockContinuationOutput *m_host;
        std::weak_ptr<int> m_alive;
        SubmissionWitness m_witness;
        std::uint64_t m_token;
        CBox m_box;
        double m_scale;
    };
}  // namespace

CHyprStockContinuationOutput *CHyprStockContinuationOutput::s_capture_owner = nullptr;

bool CHyprStockContinuationOutput::Footprint::needs_repair(
    const PHLMONITOR &output) const noexcept {
    return capture_dirty || (mirror_dirty && mirrored(output));
}
const hyprimate::shader::ContinuationDeclaration *CHyprStockContinuationOutput::observation_scope(
    const ScopedContinuation &scope) const noexcept {
    const auto *decl = m->declaration(scope.key.prepared_generation, scope.key.declaration);
    return decl && decl->observation_scope ==
                       hyprimate::shader::ContinuationObservationScope::CurrentOutput
               ? decl
               : nullptr;
}

void CHyprStockContinuationOutput::remove_capture_hooks() noexcept {
    m_capture_hooks_active = false;
    for (const auto &foot : m_feet) {
        if (!foot.capture_dirty && !foot.mirror_dirty) continue;
        if (const auto monitor = foot.native_monitor.lock()) {
            if (monitor->resources()) monitor->resources()->invalidateMirrorFB();
            monitor->m_damage.damageEntire();
            monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }
    if (m_commit_hook) HyprlandAPI::removeFunctionHook(m->plugin, m_commit_hook);
    if (m_save_hook) HyprlandAPI::removeFunctionHook(m->plugin, m_save_hook);
    m_commit_hook = nullptr;
    m_save_hook = nullptr;
    if (s_capture_owner == this) s_capture_owner = nullptr;
}

bool CHyprStockContinuationOutput::save_mirror_hook(
    Render::GL::CHyprOpenGLImpl *gl, Render::CRenderContext &ctx, const CBox &box) {
    auto *self = s_capture_owner;
    if (!self || !self->m_save_hook || !self->m_save_hook->m_original) return false;
    const auto original = reinterpret_cast<bool (*)(
        Render::GL::CHyprOpenGLImpl *, Render::CRenderContext &, const CBox &)>(
        self->m_save_hook->m_original);
    const auto monitor = ctx.m_data.pMonitor.lock();
    auto *foot =
        monitor ? self->footprint(self->m->port.monitor_identity(monitor), false) : nullptr;
    if (!monitor) {
        bool dirty = false;
        for (const auto &entry : self->m_feet) dirty |= entry.capture_dirty || entry.mirror_dirty;
        if (dirty) return false;
    }
    if (!foot || !foot->needs_repair(monitor)) return original(gl, ctx, box);
    bool latest = false;
    for (const auto &frame : self->m->frames)
        if (frame.monitor.lock() == monitor && frame.stamp.frame &&
            frame.stamp.frame == foot->repair_frame)
            latest = true;
    const auto size = monitor->m_transformedSize;
    const bool positiveSize = size.x > 0 && size.y > 0;
    const bool hookRoute = ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
                           ctx.m_swapchainAcquired && !ctx.readOnlyEffects() &&
                           !ctx.m_renderingCapture && !ctx.m_renderingSnapshot &&
                           !ctx.m_gl.fakeFrame && positiveSize;
    CRegion missing;
    if (hookRoute) {
        missing = CRegion{0, 0, size.x, size.y};
        missing.subtract(ctx.m_data.finalDamage);
    }
    const bool repair =
        latest && foot->native_monitor.lock() == monitor && hookRoute && missing.empty();
    if (repair && original(gl, ctx, box)) {
        foot->capture_dirty = false;
        if (mirrored(monitor)) foot->mirror_dirty = false;
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto frame = foot->repair_frame;
        std::fprintf(stderr,
            "[hyprimate] stock continuation capture repaired output=%llu frame=%llu\n",
            static_cast<unsigned long long>(foot->monitor),
            static_cast<unsigned long long>(frame));
#endif
        foot->repair_frame = 0;
        return true;
    }
    monitor->m_damage.damageEntire();
    monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    return false;
}

void CHyprStockContinuationOutput::output_commit_hook(
    Screenshare::CScreenshareManager *manager, PHLMONITOR monitor, bool prepared) {
    auto *self = s_capture_owner;
    if (!self || !self->m_commit_hook || !self->m_commit_hook->m_original) return;
    const auto original =
        reinterpret_cast<void (*)(Screenshare::CScreenshareManager *, PHLMONITOR, bool)>(
            self->m_commit_hook->m_original);
    const auto *foot =
        monitor ? self->footprint(self->m->port.monitor_identity(monitor), false) : nullptr;
    const bool dirty = foot && foot->needs_repair(monitor);
    if (dirty && copying_or_mirrored(monitor)) {
        monitor->m_damage.damageEntire();
        monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }
    original(manager, monitor, prepared && !dirty);
}

CHyprStockContinuationOutput::CHyprStockContinuationOutput(void *plugin,
    CHyprWindowPort &port,
    ContinuationBroker &broker,
    hyprimate::shader::ShaderWallpaper &wallpaper)
    : CHyprContinuationBase(plugin, port, broker), m_wallpaper(wallpaper) {
}

CHyprStockContinuationOutput::~CHyprStockContinuationOutput() {
    shutdown();
}

void CHyprStockContinuationOutput::shutdown() noexcept {
    if (!m_alive) return;
    remove_capture_hooks();
    m_alive.reset();
    hyprimate::hyprland::remove_queued_pass(CONTINUATION_PASS);
    if (!m->installed) return;
    revoke_producers();
    CHyprStockContinuationOutput::invalidate({});
    finish_revoke();
    m->installed = false;
}

bool CHyprStockContinuationOutput::install() noexcept {
    if (!m_alive || m->installed || !m->callbacks) return false;
    const auto version = HyprlandAPI::getHyprlandVersion(m->plugin);
    const bool audited = audited_release(version);
    if (!audited)
        LOG(Log::WARN,
            "[hyprimate] stock capture hooks disabled: unaudited Hyprland release hash={} "
            "tag={} branch={} commits={} message={}",
            version.hash,
            version.tag,
            version.branch,
            version.commits,
            version.message);
#ifdef HYPRIMATE_DIAGNOSTICS
    if (audited)
        std::fprintf(stderr,
            "[hyprimate] stock capture version=%s supported=%d occupied=%d\n",
            version.hash.c_str(),
            int(audited),
            int(s_capture_owner != nullptr));
#endif
    if (!s_capture_owner && audited) {
        const auto exact = [](const std::vector<SFunctionMatch> &matches,
                               const char *signature) -> void * {
            void *address = nullptr;
            unsigned count = 0;
            for (const auto &match : matches)
                if (match.demangled == signature) {
                    address = match.address;
                    ++count;
                }
            return count == 1 ? address : nullptr;
        };
        const auto save = exact(HyprlandAPI::findFunctionsByName(m->plugin, "saveBufferForMirror"),
            "Render::GL::CHyprOpenGLImpl::saveBufferForMirror(Render::CRenderContext&, "
            "Hyprutils::Math::CBox const&)");
        const auto commit = exact(HyprlandAPI::findFunctionsByName(m->plugin, "onOutputCommit"),
            "Screenshare::CScreenshareManager::onOutputCommit(Hyprutils::Memory::CSharedPointer<"
            "Monitor::CMonitor>, bool)");
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] stock capture hooks save=%d commit=%d\n",
            int(save != nullptr),
            int(commit != nullptr));
#endif
        if (save && commit) {
            s_capture_owner = this;
            m_save_hook = HyprlandAPI::createFunctionHook(
                m->plugin, save, reinterpret_cast<const void *>(&save_mirror_hook));
            m_commit_hook = HyprlandAPI::createFunctionHook(
                m->plugin, commit, reinterpret_cast<const void *>(&output_commit_hook));
            if (m_save_hook && m_commit_hook && m_save_hook->hook() && m_commit_hook->hook())
                m_capture_hooks_active = true;
            else
                remove_capture_hooks();
        }
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    if (audited)
        std::fprintf(stderr,
            "[hyprimate] stock capture enforcement active=%d\n",
            int(m_capture_hooks_active));
#endif
    m->installed = true;
    return true;
}

std::uint64_t &CHyprStockContinuationOutput::incarnation(MonitorId monitor) noexcept {
    for (std::size_t i = 0; i < m_incarnation_monitor.size(); ++i)
        if (m_incarnation_monitor[i] == monitor) return m_incarnations[i];
    for (std::size_t i = 0; i < m_incarnation_monitor.size(); ++i)
        if (!m_incarnation_monitor[i]) {
            m_incarnation_monitor[i] = monitor;
            m_incarnations[i] = 1;
            return m_incarnations[i];
        }
    // More monitors than slots: reuse the last, which only costs a spurious epoch bump.
    m_incarnation_monitor.back() = monitor;
    m_incarnations.back() = 1;
    return m_incarnations.back();
}

CHyprStockContinuationOutput::Output *CHyprStockContinuationOutput::find(
    const PHLMONITOR &monitor) noexcept {
    for (auto &o : m_outputs)
        if (o.used && o.monitor.lock() == monitor) return &o;
    return nullptr;
}
CHyprStockContinuationOutput::Output *CHyprStockContinuationOutput::find(
    MonitorId monitor) noexcept {
    for (auto &o : m_outputs)
        if (o.used && o.witness.output.monitor == monitor) return &o;
    return nullptr;
}
CHyprStockContinuationOutput::Output *CHyprStockContinuationOutput::find(
    const SubmissionWitness &w) noexcept {
    for (auto &o : m_outputs)
        if (o.used && o.witness == w) return &o;
    return nullptr;
}

Render::CRenderContext *CHyprStockContinuationOutput::context_for(
    const Output &out) const noexcept {
    // consumer planning at RENDER_POST_WALLPAPER or RENDER_POST_WINDOWS, and the element's own
    // draw.
    if (m_planning && m_plan_output == &out) return m_plan_context;
    if (m_draw_output == &out) return m_draw_context;
    return nullptr;
}

bool CHyprStockContinuationOutput::live_route(
    const Output &out, Render::CRenderContext &ctx) const noexcept {
    const auto monitor = out.monitor.lock();
    return monitor && m->port.session_unlocked() && ctx.active() &&
           ctx.m_mode == Render::RENDER_MODE_NORMAL && ctx.m_swapchainAcquired &&
           !ctx.readOnlyEffects() && !ctx.m_renderingSnapshot && !ctx.m_renderingCapture &&
           !ctx.m_gl.fakeFrame && !ctx.m_gl.applyFinalShader &&
           !ctx.m_data.renderingTransformedSource && ctx.m_data.mouseZoomFactor == 1.F &&
           ctx.m_data.pMonitor.lock() == monitor &&
           &Render::IHyprRenderer::currentPass(ctx) == &ctx.m_pass && !monitor->isMirror() &&
           WorkspaceCaptureScope::for_context(ctx) == nullptr &&
           !WorkspaceCaptureScope::is_destination_live(ctx) &&
           monitor->m_position.x == out.witness.logical_x &&
           monitor->m_position.y == out.witness.logical_y &&
           monitor->m_size.x == out.witness.logical_width &&
           monitor->m_size.y == out.witness.logical_height &&
           m->port.workspace_identity(monitor->m_activeWorkspace) ==
               out.witness.regular_workspace &&
           m->port.workspace_identity(monitor->m_activeSpecialWorkspace) ==
               out.witness.special_workspace &&
           monitor->m_scale == out.witness.scale &&
           monitor->m_transformedSize.x == out.witness.width &&
           monitor->m_transformedSize.y == out.witness.height;
}
#ifdef HYPRIMATE_DIAGNOSTICS
const char *CHyprStockContinuationOutput::live_route_failure(
    const Output &out, Render::CRenderContext &ctx) const noexcept {
    const auto monitor = out.monitor.lock();
    if (!monitor) return "monitor_mismatch";
    if (!m->port.session_unlocked()) return "locked";
    if (!ctx.active()) return "inactive";
    if (ctx.m_mode != Render::RENDER_MODE_NORMAL) return "mode";
    if (!ctx.m_swapchainAcquired) return "swapchain";
    if (ctx.readOnlyEffects()) return "readonly";
    if (ctx.m_renderingSnapshot) return "snapshot";
    if (ctx.m_renderingCapture) return "capture";
    if (ctx.m_gl.fakeFrame) return "fake";
    if (ctx.m_gl.applyFinalShader) return "final_shader";
    if (ctx.m_data.renderingTransformedSource) return "transformed_source";
    if (ctx.m_data.mouseZoomFactor != 1.F) return "zoom";
    if (ctx.m_data.pMonitor.lock() != monitor) return "monitor_mismatch";
    if (&Render::IHyprRenderer::currentPass(ctx) != &ctx.m_pass) return "pass";
    if (monitor->isMirror()) return "mirror";
    if (WorkspaceCaptureScope::for_context(ctx) || WorkspaceCaptureScope::is_destination_live(ctx))
        return "workspace_capture";
    if (monitor->m_position.x != out.witness.logical_x ||
        monitor->m_position.y != out.witness.logical_y)
        return "position";
    if (monitor->m_size.x != out.witness.logical_width ||
        monitor->m_size.y != out.witness.logical_height)
        return "size";
    if (m->port.workspace_identity(monitor->m_activeWorkspace) != out.witness.regular_workspace)
        return "workspace";
    if (m->port.workspace_identity(monitor->m_activeSpecialWorkspace) !=
        out.witness.special_workspace)
        return "special_workspace";
    if (monitor->m_scale != out.witness.scale) return "scale";
    if (monitor->m_transformedSize.x != out.witness.width ||
        monitor->m_transformedSize.y != out.witness.height)
        return "transformed_size";
    return "unknown";
}
#endif

void CHyprStockContinuationOutput::fail(Output &o, const char *reason) noexcept {
    const auto w = o.witness;
    const auto id = w.output.monitor;
    STOCK_DENY(reason);
    m->broker.revoke_output(w.output);
    incarnation(id) += 1;
    m->discard_layers(w.output);
    for (std::size_t i = 0; i < m->scopes.size(); ++i) {
        if (!m->scopes[i] || m->scopes[i]->key.output != w.output) continue;
#ifdef HYPRIMATE_DIAGNOSTICS
        m->observations.report_sealed_retired(*m->scopes[i], "output");
#endif
        m->clear_scope(i);
    }
    for (auto &tick : m->ticks)
        if (tick && tick->continuation.key.output == w.output) tick.reset();
    m->cancel_observations_for_monitor(id);
    if (m_plan_output == &o) {
        m_plan_output = nullptr;
        m_plan_context = nullptr;
        m_planning = false;
    }
    o = {};
    if (m->callbacks) m->callbacks->on_revoked(w);
}

CHyprStockContinuationOutput::Footprint *CHyprStockContinuationOutput::footprint(
    MonitorId monitor, bool create) noexcept {
    for (auto &entry : m_feet)
        if (entry.monitor == monitor && monitor) return &entry;
    if (!create) return nullptr;
    for (auto &entry : m_feet)
        if (!entry.monitor) {
            entry = {};
            entry.monitor = monitor;
            return &entry;
        }
    return nullptr;
}
const CHyprStockContinuationOutput::Footprint *CHyprStockContinuationOutput::footprint(
    MonitorId monitor) const noexcept {
    for (const auto &entry : m_feet)
        if (entry.monitor == monitor && monitor) return &entry;
    return nullptr;
}

void CHyprStockContinuationOutput::frame(
    const PHLMONITOR &monitor, const FrameStamp &stamp) noexcept {
    CHyprContinuationBase::frame(monitor, stamp);
    if (!m->installed || !monitor) return;
    std::erase_if(m_motion, [&](const MotionDelivery &entry) {
        if (stamp.now < entry.expires) return false;
        m->broker.cancel_stock_motion(entry.token);
        return true;
    });
    if (copying_or_mirrored(monitor)) {
        for (std::size_t i = 0; i < m->scopes.size(); ++i) {
            if (!m->scopes[i] || m->scopes[i]->key.output.monitor != stamp.monitor) continue;
            const auto *decl = observation_scope(*m->scopes[i]);
            if (!decl || !observation_blocked(monitor, *decl)) continue;
            const auto scope = *m->scopes[i];
            m->retire_scope(scope);
#ifdef HYPRIMATE_DIAGNOSTICS
            std::fprintf(stderr,
                "[hyprimate] stock continuation capture scope revoked output=%llu incarnation=%llu "
                "generation=%llu declaration=%llu\n",
                static_cast<unsigned long long>(scope.key.output.monitor),
                static_cast<unsigned long long>(scope.key.output.incarnation),
                static_cast<unsigned long long>(scope.key.prepared_generation),
                static_cast<unsigned long long>(scope.key.declaration));
#endif
        }
        if (auto *foot = footprint(stamp.monitor, false); foot && foot->needs_repair(monitor)) {
            foot->repair_frame = stamp.frame;
            monitor->m_damage.damageEntire();
            monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }
    // Wakes are not window damage. Damage only what they cover: the footprint drawn last frame plus
    // a margin for this tick's growth. The first frame of a wake has no footprint yet and damages
    // the output once.
    if (!needs_frame(stamp.monitor)) {
        if (auto *foot = footprint(stamp.monitor, false)) foot->primed = false;
        return;
    }
    auto *foot = footprint(stamp.monitor, true);
    const double width = monitor->m_transformedSize.x, height = monitor->m_transformedSize.y;
    double area = 0;
    if (foot && foot->valid) {
        constexpr double margin = 96;
        const double x0 = std::max(0.0, foot->last.x - margin),
                     y0 = std::max(0.0, foot->last.y - margin);
        const double x1 = std::min(width, foot->last.x + foot->last.w + margin);
        const double y1 = std::min(height, foot->last.y + foot->last.h + margin);
        if (x1 > x0 && y1 > y0) {
            monitor->addDamage(CBox{x0, y0, x1 - x0, y1 - y0});
            area = (x1 - x0) * (y1 - y0);
        }
    } else if (!foot || !foot->primed) {
        monitor->m_damage.damageEntire();
        area = width * height;
        if (foot) foot->primed = true;
    }
    if (area == 0) {
        // Work is pending but its last drawing covered nothing (or was already erased): without
        // damage Hyprland skips the render pass, so the continuation would never tick and a later
        // tick would be refused as stalled. One pixel keeps the pass, and with it the tick, alive.
        monitor->addDamage(CBox{0, 0, 1, 1});
        area = 1;
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    std::fprintf(stderr,
        "[hyprimate] stock damage monitor=%llu area=%.0f output=%.0f\n",
        static_cast<unsigned long long>(stamp.monitor),
        area,
        width * height);
#endif
    monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
}

void CHyprStockContinuationOutput::render_begin(
    const PHLMONITOR &monitor, Render::CRenderContext &ctx) noexcept {
    if (!m->installed || !m->callbacks || !monitor) return;
    const auto id = m->port.monitor_identity(monitor);
    if (!id) return;
    auto *slot = find(monitor);
    if (slot && slot->active) {
        fail(*slot, "previous frame unresolved");
        return;
    }
    // Bindings can have observations staged later in the frame.
    const bool work =
        !m_motion.empty() ||
        std::ranges::any_of(m->observations.pending, [](const auto &item) { return item.used; }) ||
        std::ranges::any_of(m->owners, [](const auto &owner) { return owner.used; }) ||
        std::ranges::any_of(m->scopes, [](const auto &scope) { return scope.has_value(); });
    if (!work) return;
    if (!m->port.session_unlocked()) {
        STOCK_DENY("render_begin not a live route reason=locked");
        return;
    }
    // Rotated outputs are not supported by the full-size private layer.
    if (static_cast<unsigned>(monitor->m_transform) != 0) {
        STOCK_DENY("rotated output");
        return;
    }
    const FrameStamp *stamp = nullptr;
    for (const auto &item : m->frames)
        if (item.monitor.lock() == monitor) {
            stamp = &item.stamp;
            break;
        }
    if (!stamp || !stamp->frame || stamp->monitor != id || m_next_serial == UINT64_MAX ||
        m_next_token == UINT64_MAX) {
        STOCK_DENY("no frame stamp");
        return;
    }
    const auto regular = m->port.workspace_identity(monitor->m_activeWorkspace);
    if (!regular) {
        STOCK_DENY("no workspace");
        return;
    }
    if (!slot) {
        for (auto &o : m_outputs)
            if (!o.used) {
                slot = &o;
                break;
            }
    }
    if (!slot) {
        STOCK_DENY("no output slot");
        return;
    }
    const SubmissionWitness w{.output = {id, incarnation(id)},
        .serial = ++m_next_serial,
        .model_frame = stamp->frame,
        .regular_workspace = regular,
        .special_workspace = m->port.workspace_identity(monitor->m_activeSpecialWorkspace),
        .logical_x = monitor->m_position.x,
        .logical_y = monitor->m_position.y,
        .logical_width = monitor->m_size.x,
        .logical_height = monitor->m_size.y,
        .scale = monitor->m_scale,
        .width = static_cast<std::uint32_t>(monitor->m_transformedSize.x),
        .height = static_cast<std::uint32_t>(monitor->m_transformedSize.y),
        .transform = static_cast<std::uint8_t>(monitor->m_transform),
        .time = stamp->now,
        .evidence = ContinuationEvidence::Stock,
        .stock_token = ++m_next_token};
    Output candidate{};
    candidate.used = true;
    candidate.monitor = PHLMONITORREF{monitor};
    candidate.witness = w;
    if (!live_route(candidate, ctx)) {
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] stock continuation denied: render_begin not a live route reason=%s "
            "monitor=%llu zoom=%.3f\n",
            live_route_failure(candidate, ctx),
            static_cast<unsigned long long>(id),
            double(ctx.m_data.mouseZoomFactor));
#endif
        return;
    }
    const Admission admission{
        .collect = true, .full_repair = false, .fence_available = false, .stock_available = true};
    if (!m->broker.acquire_submission(w, admission)) {
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] stock continuation denied: broker refused acquisition mon=%llu inc=%llu "
            "serial=%llu frame=%llu ws=%llu %ux%u t=%u scale=%f\n",
            (unsigned long long)w.output.monitor,
            (unsigned long long)w.output.incarnation,
            (unsigned long long)w.serial,
            (unsigned long long)w.model_frame,
            (unsigned long long)w.regular_workspace,
            w.width,
            w.height,
            unsigned(w.transform),
            w.scale);
#endif
        return;
    }
    candidate.active = true;
    *slot = candidate;
    m->callbacks->on_acquired(w, admission);
    // A drag changes the owner's geometry every frame. Install this frame's independently
    // checked observation before revalidating the accumulated footprint for the next tick.
    if (auto *out = find(w); out && out->active && live_route(*out, ctx)) {
        process_observations(*out, ctx);
        m->validate_observations(w);
    }
}

void CHyprStockContinuationOutput::defer_motion(const SubmissionWitness &source,
    const StagedContinuation &staged,
    Handle handle,
    const Observation &owner,
    const hyprimate::Box &sweep) noexcept {
    // Stock outputs render serially, often at different refresh rates. Retain
    // only the accepted sample, never an output lease or a synthetic submission.
    for (const auto &monitor : State::monitorState()->monitors()) {
        if (!monitor || !monitor->m_dpmsStatus || mirrored(monitor) ||
            static_cast<unsigned>(monitor->m_transform) != 0)
            continue;
        const auto id = m->port.monitor_identity(monitor);
        if (!id || id == source.output.monitor) continue;
        const auto facts = m->port.monitor_facts(id);
        if (!facts || !facts->workspace || owner.screen.overlaps(facts->screen)) continue;
        const auto fragment = motion_fragment(sweep, facts->screen);
        if (!hyprimate::is_usable(fragment)) continue;
        const auto overlaps = m->port.monitors_overlapping(fragment);
        if (overlaps.size() != 1 || overlaps.front() != id) continue;
        const ScopedContinuation destination{
            {staged.producer.prepared_generation, staged.declaration, {id, incarnation(id)}},
            owner.pinned ? ScopeKey{ScopeKind::Pinned, 0}
                         : ScopeKey{ScopeKind::Regular, facts->workspace}};
        if (m_motion.size() >= ContinuationBroker::MAX_PRODUCERS) return;
        const auto token = m->broker.defer_stock_motion(staged, source, destination);
        if (!token) continue;
        try {
            m_motion.push_back({token,
                destination,
                staged,
                handle,
                owner,
                facts->screen,
                fragment,
                facts->scale,
                facts->workspace,
                facts->special_workspace,
                source.time + std::chrono::seconds(2)});
        } catch (...) {
            m->broker.cancel_stock_motion(token);
            return;
        }
        m->port.schedule(id);
    }
}

void CHyprStockContinuationOutput::collect_motion(const Output &out) noexcept {
    const auto w = out.witness;
    const auto monitor = out.monitor.lock();
    // Preserve sample order, including when a slower monitor has more than
    // one fragment waiting. No fragment can survive a changed output epoch.
    while (out.active && out.witness == w) {
        const auto next = std::ranges::find_if(m_motion, [&](const MotionDelivery &entry) {
            return entry.destination.key.output.monitor == w.output.monitor;
        });
        if (next == m_motion.end()) return;
        // Retiring a scope can synchronously invalidate an output and its queue.
        const auto delivery = *next;
        m_motion.erase(next);
        const auto &scope = delivery.destination;
        const auto *decl = observation_scope(scope);
        const auto now = m->port.observe_id(delivery.owner.window);
        if (w.output != scope.key.output || w.time >= delivery.expires ||
            w.regular_workspace != delivery.regular || w.special_workspace != delivery.special ||
            w.scale != delivery.scale ||
            delivery.screen !=
                hyprimate::Box{w.logical_x, w.logical_y, w.logical_width, w.logical_height} ||
            !scoped_observation_capture_exclusion() || !decl ||
            decl->wallpaper != hyprimate::shader::ContinuationWallpaper::Original ||
            observation_blocked(monitor, *decl) || !now ||
            !m->observations.motion_owner_valid(delivery.owner, *now) ||
            !current_output_footprint(
                delivery.fragment, w, m->port.monitors_overlapping(delivery.fragment)) ||
            !monitor->m_dpmsStatus) {
            m->broker.cancel_stock_motion(delivery.token);
            continue;
        }
        const bool existing = std::ranges::any_of(
            m->scopes, [&](const auto &entry) { return entry && *entry == scope; });
        if (!m->reserve_scope(scope)) {
            m->broker.cancel_stock_motion(delivery.token);
            continue;
        }
        if (!m->broker.collect_stock_motion(delivery.token, w)) {
            m->broker.cancel_stock_motion(delivery.token);
            if (!existing) m->retire_scope(scope);
            continue;
        }
        Shared::ObservationRegistry::Pending proof{};
        proof.used = proof.approved = proof.stock_motion = true;
        proof.handle = delivery.handle;
        proof.staged = delivery.staged;
        proof.window = delivery.owner.window;
        proof.observation = delivery.owner;
        proof.geometry.footprint = delivery.fragment;
        proof.geometry.has_motion = true;
        if (!m->observations.remember(proof, scope, w)) {
            m->retire_scope(scope);
            continue;
        }
        m->remember_scope(
            delivery.staged.producer, delivery.staged.declaration, w.output, scope.scope);
    }
}

void CHyprStockContinuationOutput::process_observations(
    Output &out, Render::CRenderContext &ctx) noexcept {
    const auto w = out.witness;
    const auto monitor = out.monitor.lock();
    if (!out.active || !monitor || !live_route(out, ctx)) return;
    collect_motion(out);
    if (!out.active || out.witness != w || !live_route(out, ctx)) return;
    const auto sameBox = [](const hyprimate::Box &a, const hyprimate::Box &b) {
        return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
    };
    for (auto &item : m->observations.pending) {
#ifdef HYPRIMATE_DIAGNOSTICS
        if (item.used && item.retained && item.stamp.monitor == w.output.monitor &&
            item.staged.kind == PublicationKind::ApprovedPrepaintObservation &&
            (!item.approved || item.sample.model_frame != w.model_frame))
            std::fprintf(stderr,
                "[hyprimate] retained observation skipped reason=%s owner=%llu sample_frame=%llu "
                "frame=%llu\n",
                !item.approved ? "unapproved" : "frame",
                static_cast<unsigned long long>(item.window),
                static_cast<unsigned long long>(item.sample.model_frame),
                static_cast<unsigned long long>(w.model_frame));
#endif
        if (!item.used || !item.approved || item.stamp.monitor != w.output.monitor ||
            item.sample.model_frame != w.model_frame ||
            item.staged.kind != PublicationKind::ApprovedPrepaintObservation)
            continue;
        if (m->observations.refuse_sealed(item)) continue;
        const auto *decl =
            m->declaration(item.staged.producer.prepared_generation, item.staged.declaration);
        bool valid = scoped_observation_capture_exclusion() && decl &&
                     !observation_blocked(monitor, *decl) &&
                     decl->observation_scope ==
                         hyprimate::shader::ContinuationObservationScope::CurrentOutput &&
                     item.geometry.observation_requested;
#ifdef HYPRIMATE_DIAGNOSTICS
        if (decl &&
            decl->observation_scope ==
                hyprimate::shader::ContinuationObservationScope::CurrentOutput &&
            item.geometry.observation_requested && mirrored(monitor))
            std::fprintf(stderr,
                "[hyprimate] scoped observation denied reason=mirror output=%llu owner=%llu\n",
                static_cast<unsigned long long>(w.output.monitor),
                static_cast<unsigned long long>(item.window));
        if (!scoped_observation_capture_exclusion())
            std::fprintf(stderr,
                "[hyprimate] scoped observation denied reason=capture_exclusion_unavailable "
                "output=%llu owner=%llu\n",
                static_cast<unsigned long long>(w.output.monitor),
                static_cast<unsigned long long>(item.window));
#endif
        const auto sweep = item.geometry.footprint;
        item.stock_motion =
            valid && !item.retained && item.geometry.has_motion &&
            decl->wallpaper == hyprimate::shader::ContinuationWallpaper::Original &&
            (item.observation.pinned || item.observation.workspace == w.regular_workspace);
        if (valid) {
            // A window may slide in from beyond the output's edge, for example while it opens.
            // The trail only ever paints on this output, so only that part counts.
            if (!item.retained &&
                decl->wallpaper == hyprimate::shader::ContinuationWallpaper::Original)
                item.geometry.footprint = motion_fragment(
                    sweep, {w.logical_x, w.logical_y, w.logical_width, w.logical_height});
            const auto overlaps = m->port.monitors_overlapping(item.geometry.footprint);
            valid = current_output_footprint(item.geometry.footprint, w, overlaps);
            if (!valid) m->scoped_footprint_denied(item.geometry.footprint, w, overlaps);
        }
        bool security_revoked = !m->port.session_unlocked();
        ScopeKey scope{};
        if (item.retained) {
            const auto now = m->port.continuation_close_facts(item.fadeout.fadeout);
            const auto privacy = m->port.owner_privacy(item.window);
            const auto &before = item.fadeout;
            security_revoked |= privacy.state == OwnerPrivacyState::Unknown ||
                                privacy.protected_owner || (now && now->no_screen_share);
            if (valid && now && now->alive && now->image_available && now->no_screen_share)
                SCOPED_RECEIPT("scoped observation denied reason=protected");
            valid = valid && now && now->alive && now->image_available && !now->no_screen_share &&
                    now->continuation_owner && before.continuation_owner &&
                    *now->continuation_owner == *before.continuation_owner &&
                    now->continuation_owner->unambiguous &&
                    now->continuation_owner->window == item.window &&
                    m->close_producer(*now->continuation_owner, item.staged.producer) &&
                    now->monitor == before.monitor && now->monitor == w.output.monitor &&
                    now->workspace == before.workspace &&
                    now->workspace_bound == before.workspace_bound && now->scale == before.scale &&
                    now->blurred == before.blurred && now->pre_blur == before.pre_blur &&
                    now->pre_blur_info == before.pre_blur_info &&
                    sameBox(now->native_box, before.native_box) &&
                    now->image_size.x == before.image_size.x &&
                    now->image_size.y == before.image_size.y;
            if (valid) scope = now->continuation_owner->scope;
        } else {
            const auto now = m->port.observe_id(item.window);
            const auto &before = item.observation;
            security_revoked |= now && now->no_screen_share;
            if (valid && now && now->mapped && !now->hidden && now->no_screen_share)
                SCOPED_RECEIPT("scoped observation denied reason=protected");
            valid = valid && now && now->mapped && !now->hidden && !now->no_screen_share &&
                    now->workspace_visible && !now->workspace_moving &&
                    now->window == before.window && now->monitor == before.monitor &&
                    now->monitor == w.output.monitor && now->workspace == before.workspace &&
                    now->pinned == before.pinned && now->scale == before.scale &&
                    sameBox(now->body, before.body) && sameBox(now->capture, before.capture) &&
                    sameBox(now->screen, before.screen) &&
                    now->workspace_offset.x == before.workspace_offset.x &&
                    now->workspace_offset.y == before.workspace_offset.y &&
                    now->floating_offset.x == before.floating_offset.x &&
                    now->floating_offset.y == before.floating_offset.y;
            if (valid)
                scope = now->pinned
                            ? ScopeKey{ScopeKind::Pinned, 0}
                            : ScopeKey{now->workspace == w.special_workspace ? ScopeKind::Special
                                                                             : ScopeKind::Regular,
                                  now->workspace};
        }
        valid = valid && !security_revoked &&
                (scope.kind == ScopeKind::Pinned
                        ? !scope.workspace
                        : scope.workspace && scope.workspace == (scope.kind == ScopeKind::Special
                                                                        ? w.special_workspace
                                                                        : w.regular_workspace));
        const ScopedContinuation partition{
            {item.staged.producer.prepared_generation, item.staged.declaration, w.output}, scope};
        const ObservationRoute route{
            w.output, w.exclusion_epoch, scope, w.time + std::chrono::seconds(2)};
        if (valid && m->reserve_scope(partition) &&
            m->broker.accept_observation({item.staged,
                w,
                scope,
                {&route, 1},
                item.progress,
                item.geometry.event_seed,
                true,
                item.stock_motion})) {
            if (auto *last = m->accepted(item);
                last && m->observations.remember(item, partition, w)) {
                m->remember_scope(item.staged.producer, item.staged.declaration, w.output, scope);
                if (item.stock_motion && sweep != item.geometry.footprint)
                    defer_motion(w, item.staged, item.handle, item.observation, sweep);
                *last = {
                    item.staged.revision, item.geometry.event_seed, item.progress, true, false};
                item.noticed = true;
                continue;
            } else {
                m->broker.revoke_producer(item.staged.producer);
                m->retire_scope(partition);
            }
        } else if (security_revoked || item.geometry.completed) {
            m->broker.revoke_producer(item.staged.producer);
        } else
            m->broker.discard_staged(item.staged);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (item.retained && !valid) {
            const auto now = m->port.fadeout_facts(item.fadeout.fadeout);
            const char *why =
                !decl                                  ? "declaration"
                : !item.geometry.observation_requested ? "not_requested"
                : !now                                 ? "fadeout_missing"
                : !now->alive                          ? "fadeout_dead"
                : !now->image_available                ? "no_image"
                : !now->continuation_owner             ? "no_owner"
                : !item.fadeout.continuation_owner     ? "no_prior_owner"
                : !(*now->continuation_owner == *item.fadeout.continuation_owner) ? "owner_changed"
                : !now->continuation_owner->unambiguous                           ? "ambiguous"
                : now->continuation_owner->window != item.window                  ? "window"
                : !m->close_producer(*now->continuation_owner, item.staged.producer) ? "producer"
                : now->monitor != w.output.monitor                                   ? "monitor"
                : now->workspace != item.fadeout.workspace                           ? "workspace"
                : !sameBox(now->native_box, item.fadeout.native_box)                 ? "box"
                : (now->image_size.x != item.fadeout.image_size.x ||
                      now->image_size.y != item.fadeout.image_size.y)
                    ? "image_size"
                : security_revoked ? "security"
                                   : "scope_or_footprint";
            std::fprintf(stderr,
                "[hyprimate] retained observation denied reason=%s owner=%llu revision=%llu\n",
                why,
                static_cast<unsigned long long>(item.window),
                static_cast<unsigned long long>(item.staged.revision.value));
        }
#endif
        item = {};
    }
    // A notice closes this frame to further reports, so publish them once every window is in.
    // Otherwise a sliding neighbour keeps a new window's trail out until it stops.
    for (auto &item : m->observations.pending) {
        if (!item.used || !item.noticed) continue;
        const auto kind =
            item.geometry.completed ? ProducerNoticeKind::Completed : ProducerNoticeKind::Progress;
        const bool notified = m->broker.publish_notice({item.staged.producer,
            item.staged.declaration,
            item.staged.revision,
            kind,
            item.progress,
            item.geometry.event_seed});
        if (auto *last = m->accepted(item)) last->finished = notified && item.geometry.completed;
        if (!notified) m->broker.revoke_producer(item.staged.producer);
#ifdef HYPRIMATE_DIAGNOSTICS
        if (notified)
            std::fprintf(stderr,
                "[hyprimate] scoped observation accepted reason=current_output owner=%llu "
                "revision=%llu\n",
                static_cast<unsigned long long>(item.window),
                static_cast<unsigned long long>(item.staged.revision.value));
#endif
        item = {};
    }
}

void CHyprStockContinuationOutput::plan(const PHLMONITOR &monitor,
    Render::CRenderContext &ctx,
    hyprimate::shader::ContinuationPlanStage stage) noexcept {
    if (!m->installed || !m->callbacks || m_planning || !monitor ||
        (stage != hyprimate::shader::ContinuationPlanStage::PostWallpaper &&
            stage != hyprimate::shader::ContinuationPlanStage::PostWindows)) {
#ifdef HYPRIMATE_DIAGNOSTICS
        if (stage == hyprimate::shader::ContinuationPlanStage::PostWallpaper ||
            stage == hyprimate::shader::ContinuationPlanStage::PostWindows)
            std::fprintf(stderr,
                "[hyprimate] stock continuation denied: plan placement installed=%d callbacks=%d "
                "planning=%d\n",
                int(m->installed),
                int(m->callbacks != nullptr),
                int(m_planning));
#endif
        return;
    }
    auto *out = find(monitor);
    if (!out || !out->active) {
        // No admitted submission this frame: nothing to plan (not an error).
        return;
    }
    if (!live_route(*out, ctx)) {
        STOCK_DENY("plan: placement context is not a live route");
        return;
    }
    process_observations(*out, ctx);
    const auto w = out->witness;
    m_planning = true;
    m_plan_context = &ctx;
    m_plan_output = out;
    m->callbacks->on_plan(w, stage);
    m_planning = false;
    m_plan_context = nullptr;
    m_plan_output = nullptr;
}

bool CHyprStockContinuationOutput::queue(const SubmissionWitness &w,
    hyprimate::shader::ContinuationPlanStage stage,
    std::uint64_t token) noexcept {
    auto *out = find(w);
    if (!token || !out || !out->active || !m_planning || m_plan_output != out || !m_plan_context ||
        (stage != hyprimate::shader::ContinuationPlanStage::PostWallpaper &&
            stage != hyprimate::shader::ContinuationPlanStage::PostWindows) ||
        m->layer_pool.rendering() || !live_route(*out, *m_plan_context))
        return false;
    try {
        Render::IHyprRenderer::addPassElement(*m_plan_context,
            makeUnique<CStockPassElement>(
                this, m_alive, w, token, CBox{0, 0, double(w.width), double(w.height)}, w.scale));
    } catch (...) {
        return false;
    }
    if (stage == hyprimate::shader::ContinuationPlanStage::PostWallpaper)
        out->wallpaper_token = token;
    out->issued = true;
    return true;
}

bool CHyprStockContinuationOutput::execute_element(const SubmissionWitness &w,
    std::uint64_t token,
    Render::CRenderContext &ctx,
    const CRegion &damage) noexcept {
    auto *out = find(w);
    if (!out || !out->active || !m->callbacks || m_draw_output) {
        STOCK_DENY("element: no active output or nested");
        return false;
    }
    if (!live_route(*out, ctx)) {
#ifdef HYPRIMATE_DIAGNOSTICS
        const auto mon = out->monitor.lock();
        std::fprintf(stderr,
            "[hyprimate] stock continuation denied: element not a live route unlocked=%d active=%d "
            "mode=%d acquired=%d ro=%d snap=%d cap=%d fake=%d final=%d xform=%d mon=%d pass=%d\n",
            int(m->port.session_unlocked()),
            int(ctx.active()),
            int(ctx.m_mode),
            int(ctx.m_swapchainAcquired),
            int(ctx.readOnlyEffects()),
            int(ctx.m_renderingSnapshot),
            int(ctx.m_renderingCapture),
            int(ctx.m_gl.fakeFrame),
            int(ctx.m_gl.applyFinalShader),
            int(ctx.m_data.renderingTransformedSource),
            int(ctx.m_data.pMonitor.lock() == mon),
            int(&Render::IHyprRenderer::currentPass(ctx) == &ctx.m_pass));
#endif
        return false;
    }
    if (!m->validate_observations(w)) return false;
    std::array<hyprimate::Box, 64> rectangles{};
    std::size_t count = 0;
    bool overflow = false;
    damage.forEachRect([&](const auto &rect) {
        if (count == rectangles.size()) {
            overflow = true;
            return;
        }
        rectangles[count++] = {
            double(rect.x1), double(rect.y1), double(rect.x2 - rect.x1), double(rect.y2 - rect.y1)};
    });
    if (overflow) return false;
    m_draw_context = &ctx;
    m_draw_damage = &damage;
    m_draw_token = token;
    m_draw_output = out;
#ifdef HYPRIMATE_DIAGNOSTICS
    RasterPoolReceipts *receipts = nullptr;
    if (raster_pool_detail_enabled() && !raster_pool_receipts) {
        static thread_local RasterPoolReceipts storage;
        storage.count = storage.dropped = 0;
        raster_pool_receipts = receipts = &storage;
    }
#endif
    m->callbacks->on_draw(w, token, {rectangles.data(), count});
    const auto *after = find(w);
    const bool executed = after && after->executed;
    m_draw_context = nullptr;
    m_draw_damage = nullptr;
    m_draw_token = 0;
    m_draw_output = nullptr;
#ifdef HYPRIMATE_DIAGNOSTICS
    if (!receipts) return executed;
    raster_pool_receipts = nullptr;
    // The clock and receipt write perturb acquire slightly; stderr is deferred
    // until the draw callback and its consumer timing scopes have returned.
    for (std::size_t i = 0; i < receipts->count; ++i) {
        const auto &r = receipts->entries[i];
        std::fprintf(stderr,
            "continuation raster_pool output=%llu incarnation=%llu submission=%llu placement=%llu "
            "monotonic_ns=%llu width=%u height=%u result=%s\n",
            static_cast<unsigned long long>(r.output),
            static_cast<unsigned long long>(r.incarnation),
            static_cast<unsigned long long>(r.submission),
            static_cast<unsigned long long>(r.placement),
            static_cast<unsigned long long>(r.monotonic_ns),
            r.width,
            r.height,
            r.allocated ? "allocated" : "hit");
    }
    if (receipts->dropped)
        std::fprintf(stderr, "continuation raster_pool dropped=%zu\n", receipts->dropped);
#endif
    return executed;
}

void CHyprStockContinuationOutput::render_end(const PHLMONITOR &monitor) noexcept {
    if (!m->installed || !m->callbacks || !monitor) return;
    auto *out = find(monitor);
    if (!out || !out->active) {
        // A locked pass cannot certify repair of the live desktop backing.
        if (m->port.session_unlocked())
            if (auto *foot = footprint(m->port.monitor_identity(monitor), false))
                foot->valid = false;
        return;
    }
    const auto w = out->witness;
    const bool ticked = std::ranges::any_of(m->ticks, [&](const auto &tick) {
        return tick && tick->continuation.key.output == w.output && tick->submission == w.serial;
    });
    // Once a tick has begun its simulator is mutated: an issued element that never
    // ran cannot be rolled back, so the output fails closed. A tick that issued
    // no element (nothing visible to draw) has nothing to execute.
    if (ticked && out->issued && !out->executed) {
        fail(*out, "tick began but element never executed");
        return;
    }
    if (auto *foot = footprint(w.output.monitor, false)) {
        foot->valid = foot->has_current;
        foot->last = foot->current;
        foot->has_current = false;
    }
    if (!m->validate_observations(w) || !m->broker.finish_stock_frame(w)) {
        fail(*out, "stock frame incomplete");
        return;
    }
    for (auto &tick : m->ticks)
        if (tick && tick->continuation.key.output == w.output && tick->submission == w.serial)
            tick.reset();
    // Keep the epoch reachable for revocation between renders, not the transaction.
    out->active = false;
    m->callbacks->on_composed({w, std::nullopt, {}, ContinuationEvidence::Stock});
}

void CHyprStockContinuationOutput::invalidate(const PHLMONITORREF &monitor) noexcept {
    const auto id = monitor ? m->port.monitor_identity(monitor.lock()) : 0;
    std::erase_if(m_motion, [&](const MotionDelivery &entry) {
        if (id && id != entry.destination.key.output.monitor && id != entry.owner.monitor)
            return false;
        m->broker.cancel_stock_motion(entry.token);
        return true;
    });
    for (auto &o : m_outputs)
        if (o.used && (!monitor || o.monitor == monitor)) fail(o, "invalidated");
}

void CHyprStockContinuationOutput::remove_monitor(const PHLMONITOR &monitor) noexcept {
    if (!m->installed || !monitor) return;
    const auto id = m->port.monitor_identity(monitor);
    invalidate(PHLMONITORREF{monitor});
    for (std::size_t i = 0; i < m->scopes.size(); ++i) {
        if (!m->scopes[i] || m->scopes[i]->key.output.monitor != id) continue;
#ifdef HYPRIMATE_DIAGNOSTICS
        m->observations.report_sealed_retired(*m->scopes[i], "output");
#endif
        const auto output = m->scopes[i]->key.output;
        m->broker.revoke_output(output);
        m->discard_layers(output);
        m->clear_scope(i);
    }
    m->broker.revoke_output({id, incarnation(id)});
    ++incarnation(id);
    if (auto *foot = footprint(id, false)) {
        if ((foot->capture_dirty || foot->mirror_dirty) && monitor->resources())
            monitor->resources()->invalidateMirrorFB();
        *foot = {};
    }
    m->cancel_observations_for_monitor(id);
    for (auto &frame : m->frames)
        if (frame.stamp.monitor == id) frame = {};
    m->broker.forget_monitor(id);
}

bool CHyprStockContinuationOutput::needs_frame(MonitorId monitor) const noexcept {
    if (!m->installed) return false;
    for (const auto &entry : m_motion)
        if (entry.destination.key.output.monitor == monitor) return true;
    if (m->observations.sealed_on_monitor(monitor)) return true;
    if (const auto *foot = footprint(monitor); foot && foot->valid)
        return true;  // erase the last drawing once
    for (const auto &o : m_outputs)
        if (o.used && o.witness.output.monitor == monitor && o.active) return true;
    for (const auto &scope : m->scopes)
        if (scope && scope->key.output.monitor == monitor && m->broker.retained_work(*scope))
            return true;
    for (const auto &item : m->observations.pending)
        if (item.used && item.stamp.monitor == monitor) return true;
    return false;
}

std::size_t CHyprStockContinuationOutput::ready_scopes(
    const SubmissionWitness &w, std::span<ReadyScope> scopes) const noexcept {
    const Output *out = nullptr;
    for (const auto &o : m_outputs)
        if (o.used && o.witness == w) {
            out = &o;
            break;
        }
    if (!out || !out->active || !m_planning || m_plan_output != out) return scopes.size() + 1;
    const auto monitor = out->monitor.lock();
    std::size_t count = 0;
    for (const auto &scope : m->scopes) {
        if (!scope || !m->broker.scope_needs_tick(*scope, w)) continue;
        if (const auto *decl = observation_scope(*scope);
            decl && observation_blocked(monitor, *decl))
            continue;
        const auto *generation = m->generation(scope->key.prepared_generation);
        if (!generation || count == scopes.size()) return scopes.size() + 1;
        scopes[count++] = {*scope, generation->program};
    }
    return count;
}

std::optional<hyprimate::shader::ContinuationOutputFacts>
CHyprStockContinuationOutput::output_facts(
    const ScopedContinuation &scope, const SubmissionWitness &w) const noexcept {
    const Output *out = nullptr;
    for (const auto &o : m_outputs)
        if (o.used && o.witness == w) {
            out = &o;
            break;
        }
    if (!m->installed || !out || !out->active || scope.key.output != w.output ||
        !m->declaration(scope.key.prepared_generation, scope.key.declaration)) {
        STOCK_DENY("output_facts: no active output or declaration");
        return std::nullopt;
    }
    std::size_t index = 0;
    for (; index < m->scopes.size(); ++index)
        if (m->scopes[index] && *m->scopes[index] == scope) break;
    if (index == m->scopes.size()) {
        STOCK_DENY("output_facts: scope not reserved");
        return std::nullopt;
    }
    std::uint64_t seed = scope.key.prepared_generation ^
                         (w.output.monitor * 0x9e3779b97f4a7c15ULL) ^
                         (w.output.incarnation * 0xbf58476d1ce4e5b9ULL) ^ scope.scope.workspace ^
                         (std::uint64_t(index + 1) << 32);
    if (!seed) seed = 1;
    return hyprimate::shader::ContinuationOutputFacts{
        {w.logical_x, w.logical_y, w.logical_width, w.logical_height},
        w.scale,
        scope.scope.kind == ScopeKind::Regular ? static_cast<std::uint32_t>(index + 1) : 0U,
        scope.scope.kind == ScopeKind::Special ? static_cast<std::uint32_t>(index + 1) : 0U,
        seed};
}
bool CHyprStockContinuationOutput::with_original_wallpaper(const SubmissionWitness &w,
    const hyprimate::shader::OriginalWallpaperRequest &request,
    hyprimate::shader::OriginalWallpaperRender render,
    void *data) noexcept {
    using namespace hyprimate::shader;
    auto *out = find(w);
    auto *ctx = out && m_draw_output == out ? m_draw_context : nullptr;
    const auto monitor = out ? out->monitor.lock() : PHLMONITOR{};
    const auto exactCrop =
        request.logical_crop.x == w.logical_x && request.logical_crop.y == w.logical_y &&
        request.logical_crop.w == w.logical_width && request.logical_crop.h == w.logical_height;
    const auto eglContext = eglGetCurrentContext();
    const auto eglDisplay = eglGetCurrentDisplay();
    const auto authorized = [&]() -> std::optional<OriginalWallpaper> {
        if (!m->installed || !m_capture_hooks_active || !out || !out->active || out->witness != w ||
            !ctx || !render || !exactCrop || request.max_bilinear_taps || !monitor ||
            mirrored(monitor) || !m->port.session_unlocked() || !live_route(*out, *ctx) ||
            !m->validate_observations(w) || !m_draw_token || m_draw_token != out->wallpaper_token ||
            eglContext == EGL_NO_CONTEXT || eglDisplay == EGL_NO_DISPLAY ||
            eglGetCurrentContext() != eglContext || eglGetCurrentDisplay() != eglDisplay)
            return std::nullopt;
        auto source = m_wallpaper.original_wallpaper(monitor);
        if (!source || !source.texture->m_texID || !source.texture->ok()) return std::nullopt;
        return source;
    };
    const auto source = authorized();
    if (!source) return false;
    const auto owner = source->owner.lock();
    const OriginalWallpaperEvidence evidence{.witness = w,
        .texture_identity = reinterpret_cast<std::uintptr_t>(source->texture.get()),
        .owner_identity = reinterpret_cast<std::uintptr_t>(owner.get()),
        .content_revision = 0,
        .context_owner = reinterpret_cast<std::uintptr_t>(ctx),
        .egl_owner = reinterpret_cast<std::uintptr_t>(eglContext),
        .egl_display_owner = reinterpret_cast<std::uintptr_t>(eglDisplay),
        .privacy_epoch = 0,
        .uv = source->uv,
        .width = static_cast<std::uint32_t>(source->texture->m_size.x),
        .height = static_cast<std::uint32_t>(source->texture->m_size.y),
        .source_public = true};
    if (!evidence.texture_identity || !evidence.width || !evidence.height) return false;
    const OriginalWallpaperView view{evidence, source->texture->m_texID};
    const bool rendered = render(data, view);
    const auto after = authorized();
    if (!rendered || !after || after->texture.get() != source->texture.get() ||
        after->owner.lock() != owner || after->uv != source->uv ||
        after->texture->m_size != source->texture->m_size)
        return false;
#ifdef HYPRIMATE_DIAGNOSTICS
    std::fprintf(stderr,
        "[hyprimate] continuation original wallpaper sampled output=%llu submission=%llu\n",
        static_cast<unsigned long long>(w.output.monitor),
        static_cast<unsigned long long>(w.serial));
#endif
    return true;
}

bool CHyprStockContinuationOutput::validate_original_wallpaper(const SubmissionWitness &w,
    const hyprimate::shader::OriginalWallpaperRequest &request,
    const hyprimate::shader::OriginalWallpaperEvidence &evidence) noexcept {
    if (evidence.witness != w || !evidence.source_public || !evidence.texture_identity ||
        evidence.context_owner != reinterpret_cast<std::uintptr_t>(m_draw_context) ||
        evidence.egl_owner != reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()) ||
        evidence.egl_display_owner != reinterpret_cast<std::uintptr_t>(eglGetCurrentDisplay()) ||
        evidence.content_revision != 0 || request.max_bilinear_taps ||
        request.logical_crop.x != w.logical_x || request.logical_crop.y != w.logical_y ||
        request.logical_crop.w != w.logical_width || request.logical_crop.h != w.logical_height)
        return false;
    const auto *out = find(w);
    const auto monitor = out ? out->monitor.lock() : PHLMONITOR{};
    if (!m->installed || !m_capture_hooks_active || !out || !out->active || !monitor ||
        mirrored(monitor) || !m->port.session_unlocked() || !m_draw_context ||
        m_draw_output != out || m_draw_token != out->wallpaper_token ||
        !live_route(*out, *m_draw_context) || !m->validate_observations(w))
        return false;
    const auto source = m_wallpaper.original_wallpaper(monitor);
    const auto owner = source.owner.lock();
    return source && source.texture->ok() && source.texture->m_texID &&
           reinterpret_cast<std::uintptr_t>(source.texture.get()) == evidence.texture_identity &&
           reinterpret_cast<std::uintptr_t>(owner.get()) == evidence.owner_identity &&
           source.uv == evidence.uv &&
           static_cast<std::uint32_t>(source.texture->m_size.x) == evidence.width &&
           static_cast<std::uint32_t>(source.texture->m_size.y) == evidence.height;
}

bool CHyprStockContinuationOutput::original_wallpaper_identity_still_authorized(
    const SubmissionWitness &w,
    const hyprimate::shader::OriginalWallpaperRequest &request,
    const hyprimate::shader::OriginalWallpaperEvidence &evidence) noexcept {
    if (evidence.witness.output != w.output || evidence.content_revision != 0 ||
        request.max_bilinear_taps || request.logical_crop.x != w.logical_x ||
        request.logical_crop.y != w.logical_y || request.logical_crop.w != w.logical_width ||
        request.logical_crop.h != w.logical_height)
        return false;
    const auto *out = find(w);
    auto *ctx = out && m_draw_output == out ? m_draw_context : nullptr;
    const auto monitor = out ? out->monitor.lock() : PHLMONITOR{};
    if (!m->installed || !m_capture_hooks_active || !out || !out->active || !monitor || !ctx ||
        mirrored(monitor) || !m->port.session_unlocked() || m_draw_token != out->wallpaper_token ||
        !live_route(*out, *ctx) || !m->validate_observations(w))
        return false;
    const auto source = m_wallpaper.original_wallpaper(monitor);
    const auto owner = source.owner.lock();
    // The old raster is never presented: this only decides whether its simulator can
    // remain alive while the prior footprint is repaired by this frame's damage.
    return source && source.texture->ok() && source.texture->m_texID &&
           reinterpret_cast<std::uintptr_t>(source.texture.get()) == evidence.texture_identity &&
           reinterpret_cast<std::uintptr_t>(owner.get()) == evidence.owner_identity &&
           source.uv == evidence.uv &&
           static_cast<std::uint32_t>(source.texture->m_size.x) == evidence.width &&
           static_cast<std::uint32_t>(source.texture->m_size.y) == evidence.height;
}

bool CHyprStockContinuationOutput::stage_screen(
    const ScreenTick &t, const ScreenMaterial &s) noexcept {
    if (s.placements & ~(POST | POST_WALLPAPER)) {
        STOCK_DENY("stage_screen: unsupported placement");
        return false;
    }
    const auto *out = find(t.continuation.key.output.monitor);
    if (!(m->installed && out && out->active && out->witness.output == t.continuation.key.output &&
            out->witness.serial == t.submission)) {
        STOCK_DENY("stage_screen: output mismatch");
        return false;
    }
    if (!m->broker.stage_screen(t, s)) {
#ifdef HYPRIMATE_DIAGNOSTICS
        std::fprintf(stderr,
            "[hyprimate] stock continuation denied: broker refused screen placements=%llu "
            "footprint=%g,%g %gx%g\n",
            static_cast<unsigned long long>(s.placements),
            s.footprint.x,
            s.footprint.y,
            s.footprint.w,
            s.footprint.h);
#endif
        return false;
    }
    return true;
}

std::optional<hyprimate::shader::ContinuationLayer> CHyprStockContinuationOutput::acquire_layer(
    const SubmissionWitness &w,
    const ScopedContinuation &scope,
    ScreenRevision revision,
    std::uint64_t placement,
    std::uint32_t width,
    std::uint32_t height,
    const hyprimate::shader::ContinuationGeometry &geometry) noexcept {
    const auto *out = find(w);
    auto *ctx = out ? context_for(*out) : nullptr;
    const auto deny = [](const char *why) -> std::optional<hyprimate::shader::ContinuationLayer> {
        STOCK_DENY(why);
        return std::nullopt;
    };
    if (!ctx) return deny("acquire_layer: no plan context");
    if (!out->active) return deny("acquire_layer: output inactive");
    if (m_buffer_updating) return deny("acquire_layer: already rendering a layer");
    if (!live_route(*out, *ctx)) return deny("acquire_layer: not a live route");
    if (!m->current_tick(w, scope, revision)) return deny("acquire_layer: no matching tick");
    const auto result = m->layer_pool.acquire(
        w, scope, revision, placement, width, height, geometry, ctx->m_data.mainFB);
    if (result.failure) return deny(result.failure);
#ifdef HYPRIMATE_DIAGNOSTICS
    if (raster_pool_receipts && placement) {
        auto &receipts = *raster_pool_receipts;
        if (receipts.count == receipts.entries.size()) {
            ++receipts.dropped;
        } else {
            timespec now{};
            const auto timestamp =
                clock_gettime(CLOCK_MONOTONIC, &now) == 0
                    ? std::uint64_t(now.tv_sec) * 1000000000ULL + std::uint64_t(now.tv_nsec)
                    : 0;
            receipts.entries[receipts.count++] = {w.output.monitor,
                w.output.incarnation,
                w.serial,
                placement,
                timestamp,
                width,
                height,
                result.allocated};
        }
    }
#endif
    return result.layer;
}

bool CHyprStockContinuationOutput::supports_buffer_update() const noexcept {
    static const bool ENABLED = [] {
        const char *value = std::getenv("HYPRIMATE_CONTINUATION_BUFFER_UPDATE");
        return value && std::strcmp(value, "1") == 0;
    }();
    return ENABLED;
}

bool CHyprStockContinuationOutput::with_buffer_update(const SubmissionWitness &w,
    const ScreenTick &requested,
    hyprimate::shader::ContinuationBufferUpdate update,
    void *data) noexcept {
    if (!supports_buffer_update() || !update || m_buffer_updating || m->layer_pool.rendering())
        return false;
    const auto context = eglGetCurrentContext();
    const auto display = eglGetCurrentDisplay();
    auto *out = find(w);
    auto *ctx = out && m_planning && m_plan_output == out ? m_plan_context : nullptr;
    if (!ctx || context == EGL_NO_CONTEXT || display == EGL_NO_DISPLAY) return false;
    const auto *generation = m->generation(requested.continuation.key.prepared_generation);
    const auto program = generation ? generation->program : nullptr;
    const auto owner = program ? program->owner : nullptr;
    if (!program || !owner) return false;
    const auto valid = [&]() {
        if (!m->installed || !m_planning || m_plan_output != out || m_plan_context != ctx ||
            find(w) != out || !out->active || w.transform != 0 ||
            eglGetCurrentContext() != context || eglGetCurrentDisplay() != display ||
            !live_route(*out, *ctx) ||
            !m->declaration(requested.continuation.key.prepared_generation,
                requested.continuation.key.declaration))
            return false;
        const auto *current_generation =
            m->generation(requested.continuation.key.prepared_generation);
        if (!current_generation || current_generation->program != program ||
            program->owner != owner || !owner->matches_compositor() ||
            owner->classify_current() != hyprimate::gl::ContextOwnerState::Current)
            return false;
        const auto scene = ctx->m_data.mainFB;
        if (!scene ||
            hyprimate::shader::hyprland::alpha_format(scene->m_drmFormat) != DRM_FORMAT_ABGR8888 ||
            !scene->imageDescription())
            return false;
        std::size_t matches = 0;
        for (std::size_t i = 0; i < m->scopes.size(); ++i) {
            if (!m->scopes[i] || *m->scopes[i] != requested.continuation || !m->ticks[i]) continue;
            const auto &tick = *m->ticks[i];
            if (tick.continuation == requested.continuation &&
                tick.revision == requested.revision && tick.submission == requested.submission &&
                tick.time == requested.time && tick.elapsed == requested.elapsed &&
                tick.packets == requested.packets && tick.notices == requested.notices &&
                tick.visible == requested.visible)
                ++matches;
        }
        return matches == 1 && requested.continuation.key.output == w.output &&
               requested.submission == w.serial && requested.revision.value;
    };
    m_buffer_updating = true;
    const bool admitted = valid() && m->validate_observations(w) && valid();
    const bool ok = admitted && update(data);
    const bool result = ok && valid() && m->validate_observations(w) && valid();
    m_buffer_updating = false;
    return result;
}

bool CHyprStockContinuationOutput::with_layer_target(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer,
    hyprimate::shader::ContinuationRender render,
    void *data) noexcept {
    return with_layer_target_impl(w, layer, render, data, false);
}

bool CHyprStockContinuationOutput::with_initialized_layer_target(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer,
    hyprimate::shader::ContinuationRender render,
    void *data) noexcept {
    return with_layer_target_impl(w, layer, render, data, true);
}

bool CHyprStockContinuationOutput::with_layer_target_impl(const SubmissionWitness &w,
    const hyprimate::shader::ContinuationLayer &layer,
    hyprimate::shader::ContinuationRender render,
    void *data,
    bool initialized) noexcept {
    auto *out = find(w);
    auto *ctx = out ? context_for(*out) : nullptr;
    const auto context = eglGetCurrentContext();
    const auto display = eglGetCurrentDisplay();
    if (!ctx || !out->active || !render || m_buffer_updating || context == EGL_NO_CONTEXT ||
        display == EGL_NO_DISPLAY || !live_route(*out, *ctx)) {
        STOCK_DENY("with_layer_target: context or route");
        return false;
    }
    const auto authorize = [&](const ScopedContinuation &scope) {
        return find(w) == out && out->active && context_for(*out) == ctx &&
               eglGetCurrentContext() == context && eglGetCurrentDisplay() == display &&
               live_route(*out, *ctx) && m->current_tick(w, scope, layer.revision);
    };
    // Scratch callbacks can use the narrow guard only after initialization,
    // with CPU-only non-render passes. Material callbacks cannot run GPU kernels.
    const auto narrow = [&](const ScopedContinuation &scope) {
        const auto *generation = m->generation(scope.key.prepared_generation);
        const auto *declaration =
            m->declaration(scope.key.prepared_generation, scope.key.declaration);
        if ((!layer.placement && !initialized) || !generation || !declaration) return false;
        const auto &passes = generation->program->program.package().passes;
        return declaration->begin <= declaration->end && declaration->end <= passes.size() &&
               std::none_of(passes.begin() + declaration->begin,
                   passes.begin() + declaration->end,
                   [&](const auto &pass) {
                       return !pass.kernel.empty() ||
                              (!layer.placement && pass.phase != hyprimate::shader::Phase::Render &&
                                  (pass.cpu.empty() || pass.compute));
                   });
    };
    const auto *failure = m->layer_pool.with_target(w,
        *ctx,
        layer,
        0,
        authorize,
        narrow,
        [&](const auto &, const hyprimate::shader::ContinuationTarget &target) {
            return render(data, target);
        });
    if (!failure) return true;
    STOCK_DENY(failure);
    return false;
}

bool CHyprStockContinuationOutput::promote_layer(
    const SubmissionWitness &w, const hyprimate::shader::ContinuationLayer &layer) noexcept {
    // Stock present events cannot be associated with a witness, so there is
    // no receipt that could authorize committing a candidate layer.
    (void)w;
    (void)layer;
    STOCK_DENY("promote_layer: stock has no associated receipt");
    return false;
}

bool CHyprStockContinuationOutput::begin_paint(const SubmissionWitness &w,
    std::uint64_t token,
    const hyprimate::shader::ContinuationLayer &layer) noexcept {
    HYPRIMATE_BURN_TAIL_COST(cost, "stock_paint", w);
    auto *out = m_draw_output;
    auto *ctx = m_draw_context;
    if (!out || !ctx || out->witness != w || !out->active || !m_draw_damage || !token ||
        token != m_draw_token || w.transform != 0 || m->layer_pool.rendering() ||
        !live_route(*out, *ctx)) {
        STOCK_DENY("begin_paint: identity or route");
        return false;
    }
    if (!m->validate_observations(w) || find(w) != out || !out->active || m_draw_output != out ||
        m_draw_context != ctx || !live_route(*out, *ctx))
        return false;
    if (ctx->m_data.currentFB != ctx->m_data.mainFB ||
        (ctx->m_data.projectionType != Render::RPT_MONITOR &&
            ctx->m_data.projectionType != Render::RPT_OUTPUT) ||
        (ctx->m_data.renderModif.enabled && !ctx->m_data.renderModif.modifs.empty())) {
        STOCK_DENY("begin_paint: framebuffer, projection or render modifier");
        return false;
    }
    const auto *slot = m->layer_pool.paint_slot(w, token, layer);
    if (!slot) return false;
    if (layer.state == hyprimate::shader::ContinuationLayerState::Candidate) {
        if (!m->current_tick(w, slot->scope, layer.revision)) return false;
    } else {
        const auto committed = m->broker.replay(slot->scope, w);
        if (!committed || committed->revision != layer.revision) return false;
    }
    const auto &clip = layer.geometry.clip;
    if (!hyprimate::hyprland::ContinuationLayerPool::independent_image(*ctx, slot->image)) {
        STOCK_DENY("begin_paint: framebuffer aliasing or encoding mismatch");
        return false;
    }
    auto damage = m_draw_damage->copy().intersect(clip.x, clip.y, clip.width, clip.height);
    if (!ctx->m_data.clipBox.empty()) damage.intersect(CRegion{ctx->m_data.clipBox});
    if (damage.empty()) {
        STOCK_DENY("begin_paint: empty damage");
        return false;
    }
    Footprint *capture_foot = nullptr;
    bool copying = false;
    if (const auto *decl = observation_scope(slot->scope)) {
        const auto monitor = out->monitor.lock();
        if (!m_capture_hooks_active || observation_blocked(monitor, *decl) ||
            !(capture_foot = footprint(w.output.monitor, true)))
            return false;
        capture_foot->native_monitor = PHLMONITORREF{monitor};
        copying = monitor->needsACopyFB();
    }
    if (!m->broker.note_screen_paint(slot->scope, layer.revision, w)) {
        STOCK_DENY("begin_paint: note_screen_paint refused");
        return false;
    }
    Render::GL::CHyprOpenGLImpl::STextureRenderData data{};
    data.damage = &damage;
    data.a = 1.F;
    const hyprimate::gl::NativeMeshSamplers samplers;
    if (capture_foot) {
        // A fresh public wallpaper draw is part of the first copy's repair,
        // not new capture debt. A subsequent mirror still needs a clean frame.
        capture_foot->mirror_dirty = true;
        if (!copying) {
            capture_foot->capture_dirty = true;
            capture_foot->repair_frame = 0;
        }
    }
    Render::GL::g_pHyprOpenGL->renderTexture(
        *ctx, slot->image->getTexture(), hyprimate::hyprland::continuation_paint_box(layer), data);
    const bool ok = glGetError() == GL_NO_ERROR && find(w) == out && out->active &&
                    m_draw_context == ctx && live_route(*out, *ctx) &&
                    hyprimate::hyprland::ContinuationLayerPool::matches(*slot, w.output, layer);
    if (ok) {
        out->executed = true;
        if (auto *foot = footprint(w.output.monitor, true)) {
            const CBox box{double(clip.x), double(clip.y), double(clip.width), double(clip.height)};
            if (!foot->has_current)
                foot->current = box;
            else {
                const double x0 = std::min(foot->current.x, box.x),
                             y0 = std::min(foot->current.y, box.y);
                const double x1 = std::max(foot->current.x + foot->current.w, box.x + box.w);
                const double y1 = std::max(foot->current.y + foot->current.h, box.y + box.h);
                foot->current = CBox{x0, y0, x1 - x0, y1 - y0};
            }
            foot->has_current = true;
        }
    }
    return ok;
}

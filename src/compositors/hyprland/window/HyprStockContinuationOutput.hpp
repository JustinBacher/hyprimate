#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprutils/math/Region.hpp>

#include "HyprContinuationOutput.hpp"
namespace Render::GL {
    class CHyprOpenGLImpl;
}
namespace Screenshare {
    class CScreenshareManager;
}
namespace hyprimate::shader {
    class ShaderWallpaper;
}

// Continuation host for STOCK Hyprland: no private fence, no exclusion proof.
//
// Ordinary continuations remain source-free and draw over the windows; opt-in
// original-wallpaper continuations borrow only the authorized original source
// and draw at PostWallpaper. Their stock evidence is deliberately weaker than
// the fence's and is recorded as ContinuationEvidence::Stock:
//   issued    a PostWallpaper or PostWindows pass element was added for this frame;
//   executed  that element's draw ran in a live, real, non-capture target on
//             the intended monitor with the session unlocked.
// Stock present events cannot be associated with a witness, so they produce no
// physical receipts. A completed render advances the simulation only; its
// raster is never promoted for replay. Unfinished renders retire their scopes.
//
// Stock owner draws do not prove contributor privacy across the wake lifetime
// or capture exclusion of its composited pixels, so owner records are denied.
// Observation continuations use the separate capture and privacy safeguards.
class CHyprStockContinuationOutput final : public CHyprContinuationBase {
  public:
    CHyprStockContinuationOutput(void *plugin,
        CHyprWindowPort &port,
        hyprimate::animation::ContinuationBroker &broker,
        hyprimate::shader::ShaderWallpaper &wallpaper);
    ~CHyprStockContinuationOutput() override;

    [[nodiscard]] bool capable() const noexcept override {
        return true;
    }
    [[nodiscard]] bool install() noexcept override;
    void shutdown() noexcept override;
    [[nodiscard]] bool stock_profile() const noexcept override {
        return true;
    }
    [[nodiscard]] bool scoped_observation_capture_exclusion() const noexcept override {
        return m_capture_hooks_active;
    }
    void frame(const PHLMONITOR &, const hyprimate::animation::FrameStamp &) noexcept override;
    void render_begin(const PHLMONITOR &, Render::CRenderContext &) noexcept override;
    void plan(const PHLMONITOR &,
        Render::CRenderContext &,
        hyprimate::shader::ContinuationPlanStage) noexcept override;
    void render_end(const PHLMONITOR &) noexcept override;
    void invalidate(const PHLMONITORREF & = {}) noexcept override;
    void remove_monitor(const PHLMONITOR &) noexcept override;
    [[nodiscard]] bool needs_frame(hyprimate::animation::MonitorId) const noexcept override;
    [[nodiscard]] std::size_t ready_scopes(const hyprimate::animation::SubmissionWitness &,
        std::span<ReadyScope>) const noexcept override;
    void require_clean(const hyprimate::animation::SubmissionWitness &) noexcept override {
    }

    void stage_owner(hyprimate::animation::Handle,
        const PHLWINDOWREF &,
        Render::CRenderContext &) noexcept override {
    }
    [[nodiscard]] bool tag_transformer(
        const PHLWINDOWREF &, Render::IWindowTransformer *) noexcept override {
        return true;
    }

    std::optional<hyprimate::shader::ContinuationOutputFacts> output_facts(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::SubmissionWitness &) const noexcept override;
    bool stage_screen(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::ScreenMaterial &) noexcept override;
    bool with_original_wallpaper(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::OriginalWallpaperRequest &,
        hyprimate::shader::OriginalWallpaperRender,
        void *) noexcept override;
    bool validate_original_wallpaper(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::OriginalWallpaperRequest &,
        const hyprimate::shader::OriginalWallpaperEvidence &) noexcept override;
    bool original_wallpaper_identity_still_authorized(
        const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::OriginalWallpaperRequest &,
        const hyprimate::shader::OriginalWallpaperEvidence &) noexcept override;
    bool queue(const hyprimate::animation::SubmissionWitness &,
        hyprimate::shader::ContinuationPlanStage,
        std::uint64_t) noexcept override;
    std::optional<hyprimate::shader::ContinuationLayer> acquire_layer(
        const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::ScopedContinuation &,
        hyprimate::animation::ScreenRevision,
        std::uint64_t,
        std::uint32_t,
        std::uint32_t,
        const hyprimate::shader::ContinuationGeometry &) noexcept override;
    bool supports_buffer_update() const noexcept override;
    bool with_buffer_update(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::ScreenTick &,
        hyprimate::shader::ContinuationBufferUpdate,
        void *) noexcept override;
    bool with_layer_target(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &,
        hyprimate::shader::ContinuationRender,
        void *) noexcept override;
    bool with_initialized_layer_target(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &,
        hyprimate::shader::ContinuationRender,
        void *) noexcept override;
    bool promote_layer(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &) noexcept override;
    bool begin_paint(const hyprimate::animation::SubmissionWitness &,
        std::uint64_t,
        const hyprimate::shader::ContinuationLayer &) noexcept override;
    bool accept_body(const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId) noexcept override {
        return false;
    }
    [[nodiscard]] std::optional<std::size_t> resolve_body_tokens(
        const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId,
        std::span<std::uint64_t>) const noexcept override {
        return std::nullopt;
    }

    // Entry point of the plugin-owned pass element. Returns whether the draw ran.
    bool execute_element(const hyprimate::animation::SubmissionWitness &,
        std::uint64_t token,
        Render::CRenderContext &,
        const CRegion &damage) noexcept;
    [[nodiscard]] std::weak_ptr<int> alive() const noexcept {
        return m_alive;
    }

  private:
    bool with_layer_target_impl(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &,
        hyprimate::shader::ContinuationRender,
        void *,
        bool initialized) noexcept;
    static bool save_mirror_hook(
        Render::GL::CHyprOpenGLImpl *, Render::CRenderContext &, const CBox &);
    static void output_commit_hook(Screenshare::CScreenshareManager *, PHLMONITOR, bool);
    void remove_capture_hooks() noexcept;
    [[nodiscard]] const hyprimate::shader::ContinuationDeclaration *observation_scope(
        const hyprimate::animation::ScopedContinuation &) const noexcept;
    static CHyprStockContinuationOutput *s_capture_owner;
    CFunctionHook *m_save_hook = nullptr, *m_commit_hook = nullptr;
    bool m_capture_hooks_active = false;
    struct Output {
        bool used = false, active = false, issued = false, executed = false;
        PHLMONITORREF monitor;
        std::uint64_t wallpaper_token = 0;
        hyprimate::animation::SubmissionWitness witness{};
    };
    Output *find(const PHLMONITOR &) noexcept;
    Output *find(hyprimate::animation::MonitorId) noexcept;
    Output *find(const hyprimate::animation::SubmissionWitness &) noexcept;
    [[nodiscard]] Render::CRenderContext *context_for(const Output &) const noexcept;
    [[nodiscard]] bool live_route(const Output &, Render::CRenderContext &) const noexcept;
#ifdef HYPRIMATE_DIAGNOSTICS
    [[nodiscard]] const char *live_route_failure(
        const Output &, Render::CRenderContext &) const noexcept;
#endif
    void fail(Output &, const char *reason) noexcept;
    void process_observations(Output &, Render::CRenderContext &) noexcept;

    // Only geometry and a broker ticket cross the seam. The destination must
    // acquire its own stock submission before the packet can enter its bank.
    struct MotionDelivery {
        std::uint64_t token;
        hyprimate::animation::ScopedContinuation destination;
        hyprimate::animation::StagedContinuation staged;
        hyprimate::animation::Handle handle;
        hyprimate::animation::Observation owner;
        hyprimate::Box screen, fragment;
        double scale;
        std::uint64_t regular, special;
        hyprimate::animation::Clock::time_point expires;
    };
    std::vector<MotionDelivery> m_motion;
    void defer_motion(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::StagedContinuation &,
        hyprimate::animation::Handle,
        const hyprimate::animation::Observation &,
        const hyprimate::Box &) noexcept;
    void collect_motion(const Output &) noexcept;

    static constexpr std::size_t MAX_OUTPUTS =
        hyprimate::animation::ContinuationBroker::MAX_AGGREGATES;
    std::array<Output, MAX_OUTPUTS> m_outputs{};
    // Footprint of the wake drawn on each monitor. The next frame damages it (plus a margin for the
    // growth the next tick will add) so the old pixels are repainted and the new ones land; a frame
    // that drew nothing after a drawing one erases it once and stops.
    struct Footprint {
        hyprimate::animation::MonitorId monitor = 0;
        PHLMONITORREF native_monitor;
        std::uint64_t repair_frame = 0;
        bool capture_dirty = false;
        bool mirror_dirty = false;
        [[nodiscard]] bool needs_repair(const PHLMONITOR &) const noexcept;
        CBox last{}, current{};
        bool valid = false, has_current = false, primed = false;
    };
    std::array<Footprint, 8> m_feet{};
    Footprint *footprint(hyprimate::animation::MonitorId, bool create) noexcept;
    [[nodiscard]] const Footprint *footprint(hyprimate::animation::MonitorId) const noexcept;
    std::array<std::uint64_t, 64> m_incarnations{};
    std::array<hyprimate::animation::MonitorId, 64> m_incarnation_monitor{};
    std::uint64_t m_next_serial = 0, m_next_token = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    std::uint64_t &incarnation(hyprimate::animation::MonitorId) noexcept;
    Render::CRenderContext *m_plan_context = nullptr;
    Output *m_plan_output = nullptr;
    bool m_planning = false;
    bool m_buffer_updating = false;
    // Set only for the synchronous duration of one element draw.
    Render::CRenderContext *m_draw_context = nullptr;
    const CRegion *m_draw_damage = nullptr;
    std::uint64_t m_draw_token = 0;
    Output *m_draw_output = nullptr;
    hyprimate::shader::ShaderWallpaper &m_wallpaper;
};

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include <hyprland/src/desktop/DesktopTypes.hpp>

#include "window/ContinuationBroker.hpp"
#include "window/WindowAnimationPort.hpp"

namespace Render {
    class CRenderContext;
    class IWindowTransformer;
    class IFramebuffer;
}  // namespace Render
class CHyprContinuationPresentation;
class CHyprWindowPort;

#include "HyprContinuationBinding.hpp"
// Compositor-thread adapter. Merely constructing it probes capability; it does
// not subscribe or authorize detached paint. Consumers install explicitly only
// after their prepared producer/consumer generation is ready.
class CHyprContinuationBase : public IHyprContinuationBinding {
  public:
    ~CHyprContinuationBase() override;
    CHyprContinuationBase(const CHyprContinuationBase &) = delete;
    CHyprContinuationBase &operator=(const CHyprContinuationBase &) = delete;

    [[nodiscard]] virtual bool capable() const noexcept = 0;
    [[nodiscard]] bool installed() const noexcept override;
    [[nodiscard]] virtual bool install() noexcept = 0;
    void set_callbacks(hyprimate::shader::ContinuationCallbacks *callbacks) noexcept;
    virtual void shutdown() noexcept = 0;
    void revoke_all() noexcept;
    void revoke_handle(hyprimate::animation::Handle) noexcept override;
    void interrupt_handle(hyprimate::animation::Handle) noexcept override;
    [[nodiscard]] bool retained_handle_active(
        hyprimate::animation::Handle, hyprimate::animation::WindowId) const noexcept override;
    void retire_generation(std::uint64_t generation) noexcept;
    virtual void frame(const PHLMONITOR &, const hyprimate::animation::FrameStamp &) noexcept;
    virtual void plan(const PHLMONITOR &,
        Render::CRenderContext &,
        hyprimate::shader::ContinuationPlanStage) noexcept = 0;
    virtual void invalidate(const PHLMONITORREF & = {}) noexcept = 0;
    virtual void remove_monitor(const PHLMONITOR &) noexcept = 0;
    [[nodiscard]] virtual bool needs_frame(hyprimate::animation::MonitorId) const noexcept = 0;
    // Ordinary-render lifecycle used by the stock host; the fence host receives
    // the equivalent facts from native events and ignores these.
    virtual void render_begin(const PHLMONITOR &, Render::CRenderContext &) noexcept {
    }
    virtual void render_end(const PHLMONITOR &) noexcept {
    }
    // Optional ordinary-render hook before the window's own elements.
    virtual void before_window(
        const PHLMONITOR &, Render::CRenderContext &, const PHLWINDOW &) noexcept {
    }
    // True only for the stock profile (ordinary pass elements, no exclusion fence).
    [[nodiscard]] virtual bool stock_profile() const noexcept {
        return false;
    }
    // Scoped observations require an independently established capture exclusion boundary.
    [[nodiscard]] virtual bool scoped_observation_capture_exclusion() const noexcept {
        return false;
    }
    [[nodiscard]] std::optional<hyprimate::animation::FrameStamp> last_stamp(
        hyprimate::animation::MonitorId) const noexcept override;
    // Synchronous borrow for the exact active mapped color transformer only.
    // Missing capability, changed policy or changed submission returns no crop.
    [[nodiscard]] std::optional<LowerSceneCrop> lower_scene(Render::CRenderContext &,
        const PHLWINDOWREF &,
        const hyprimate::Box &,
        const SP<Render::IFramebuffer> &) noexcept override;
    struct ReadyScope {
        hyprimate::animation::ScopedContinuation scope;
        std::shared_ptr<hyprimate::shader::WindowProgram> program;
    };
    // Bounded snapshot; a count greater than the supplied span is a failure.
    [[nodiscard]] virtual std::size_t ready_scopes(
        const hyprimate::animation::SubmissionWitness &, std::span<ReadyScope>) const noexcept = 0;
    [[nodiscard]] bool retained_work(
        const hyprimate::animation::ScopedContinuation &) const noexcept;
#ifdef HYPRIMATE_DIAGNOSTICS
    void report_sealed_complete(const hyprimate::animation::ScopedContinuation &) const noexcept;
#endif
    [[nodiscard]] virtual std::optional<hyprimate::animation::ScreenRevision> committed_revision(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::CommitReceipt &) const noexcept;
    virtual void require_clean(const hyprimate::animation::SubmissionWitness &) noexcept = 0;
    [[nodiscard]] std::optional<hyprimate::shader::ContinuationReservation> prepare_advance(
        hyprimate::animation::Handle,
        const std::shared_ptr<hyprimate::shader::WindowProgram> &,
        hyprimate::animation::PublicationKind,
        std::uint64_t event_epoch) noexcept override;
    [[nodiscard]] hyprimate::shader::WorkerSampleReservation reserve_worker_sample(
        hyprimate::animation::Handle,
        const std::shared_ptr<hyprimate::shader::WindowProgram> &,
        hyprimate::animation::PublicationKind,
        hyprimate::animation::ProducerSample,
        hyprimate::animation::WindowId,
        float,
        std::uint64_t,
        std::uint64_t event_epoch) noexcept override;
    [[nodiscard]] std::optional<hyprimate::shader::WorkerSampleClaim> take_worker_sample(
        hyprimate::animation::Handle,
        std::uint64_t,
        hyprimate::animation::ProducerSample) noexcept override;
    void cancel_worker_sample(hyprimate::animation::Handle, std::uint64_t) noexcept override;
    [[nodiscard]] bool reserve_producer(hyprimate::animation::Handle,
        hyprimate::animation::ProducerKey,
        std::uint8_t) noexcept override;
    [[nodiscard]] bool reserve_scope(
        const hyprimate::animation::ScopedContinuation &) noexcept override;
    [[nodiscard]] std::optional<hyprimate::animation::StagedContinuation> stage_records(
        hyprimate::animation::Handle,
        hyprimate::animation::ProducerKey,
        std::uint8_t declaration,
        hyprimate::animation::OwnerRevision,
        hyprimate::animation::ProducerSample,
        std::uint16_t count,
        std::span<const std::byte>,
        hyprimate::animation::WindowId,
        float progress) noexcept override;
    [[nodiscard]] std::optional<hyprimate::animation::StagedContinuation> adopt_staged(
        hyprimate::animation::Handle,
        hyprimate::animation::ProducerKey,
        std::uint8_t declaration,
        hyprimate::animation::OwnerRevision,
        hyprimate::animation::ProducerSample,
        std::uint16_t count,
        hyprimate::animation::ReservedBlock &&input,
        hyprimate::animation::ReservedBlock &recycled,
        hyprimate::animation::WindowId,
        float progress,
        std::uint64_t token = 0) noexcept override;
    bool discard_staged(const hyprimate::animation::StagedContinuation &) noexcept override;
    bool bind_publication_receipt(const hyprimate::animation::StagedContinuation &,
        std::shared_ptr<hyprimate::animation::PublicationReceipt>,
        std::uint64_t) noexcept override;
    bool publish_notice(const hyprimate::animation::ProducerNotice &) noexcept override;
    bool seal_collection(const hyprimate::animation::SubmissionWitness &) noexcept override;
    std::optional<hyprimate::animation::ScreenTick> begin_output_tick(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::Clock::time_point,
        bool) noexcept override;
    std::optional<std::uint64_t> resolve_producer_token(
        const hyprimate::animation::ScopedContinuation &,
        hyprimate::animation::ProducerKey) const noexcept override;
    std::optional<std::size_t> resolve_body_tokens(const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId,
        std::span<std::uint64_t>) const noexcept override = 0;
    std::optional<hyprimate::shader::ContinuationOutputFacts> output_facts(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::SubmissionWitness &) const noexcept override = 0;
    std::optional<hyprimate::animation::ContinuationPacket> packet(
        const hyprimate::animation::ScreenTick &, std::size_t) const noexcept override;
    bool with_packet_bytes(const hyprimate::animation::ScreenTick &,
        hyprimate::animation::ContinuationPacketReader,
        void *) const noexcept override;
    std::optional<hyprimate::animation::ProducerNotice> notice(
        const hyprimate::animation::ScreenTick &, std::size_t) const noexcept override;
    bool stage_screen(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::ScreenMaterial &) noexcept override = 0;
    bool account_placement(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::SubmissionWitness &,
        std::uint64_t,
        hyprimate::animation::PlacementResult) noexcept override;
    bool accept_screen_draw(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::SubmissionWitness &) noexcept override;
    bool reject_screen(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::SubmissionWitness &) noexcept override;
    std::optional<hyprimate::animation::CommittedScreen> replay(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::SubmissionWitness &) const noexcept override;
    void retire_scope(const hyprimate::animation::ScopedContinuation &) noexcept override;
    bool with_post_wallpaper(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::PostWallpaperRequest &,
        hyprimate::shader::PostWallpaperRender,
        void *) noexcept override;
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
        std::uint64_t) noexcept override = 0;
    std::optional<hyprimate::shader::ContinuationLayer> acquire_layer(
        const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::ScopedContinuation &,
        hyprimate::animation::ScreenRevision,
        std::uint64_t,
        std::uint32_t,
        std::uint32_t,
        const hyprimate::shader::ContinuationGeometry &) noexcept override = 0;
    bool with_layer_target(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &,
        hyprimate::shader::ContinuationRender,
        void *) noexcept override = 0;
    bool promote_layer(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &) noexcept override = 0;
    void release_layer(const hyprimate::shader::ContinuationLayer &) noexcept override;
    bool begin_paint(const hyprimate::animation::SubmissionWitness &,
        std::uint64_t,
        const hyprimate::shader::ContinuationLayer &) noexcept override = 0;
    bool accept_body(const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId) noexcept override = 0;

    // The caller first stages real typed bytes in the broker. This binds its
    // returned value to one model handle and one physical producer frame.
    [[nodiscard]] bool remember_staged(hyprimate::animation::Handle,
        const hyprimate::animation::StagedContinuation &,
        const hyprimate::animation::ProducerSample &,
        hyprimate::animation::WindowId,
        float progress) noexcept;
    void approve_observation(hyprimate::animation::Handle,
        const hyprimate::animation::Observation &,
        const hyprimate::animation::FrameStamp &,
        const hyprimate::animation::ContinuationObservationGeometry &) noexcept override;
    void approve_close_observation(hyprimate::animation::Handle,
        const hyprimate::animation::FadeoutFacts &,
        const hyprimate::animation::FrameStamp &,
        const hyprimate::animation::ContinuationObservationGeometry &) noexcept override;
    [[nodiscard]] std::optional<hyprimate::animation::ContinuationCloseIdentity> close_identity(
        hyprimate::animation::Handle,
        hyprimate::animation::WindowId,
        hyprimate::animation::ScopeKey) const noexcept override;
    [[nodiscard]] bool tag_transformer(
        const PHLWINDOWREF &, Render::IWindowTransformer *) noexcept override = 0;
    void stage_owner(hyprimate::animation::Handle,
        const PHLWINDOWREF &,
        Render::CRenderContext &) noexcept override = 0;

  protected:
    CHyprContinuationBase(
        void *plugin, CHyprWindowPort &port, hyprimate::animation::ContinuationBroker &broker);

    // Shutdown brackets transport invalidation with common cleanup, while the
    // leaf still owns its callbacks and route state. The base destructor does not revoke.
    void revoke_producers() noexcept;
    void finish_revoke() noexcept;
    [[nodiscard]] bool body_witness() const noexcept;

    struct Shared;
    std::unique_ptr<Shared> m;

  private:
    friend class CHyprContinuationPresentation;
    [[nodiscard]] virtual bool defer_interrupt(hyprimate::animation::WindowId) const noexcept {
        return false;
    }
#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE) && defined(HYPRIMATE_CONTINUATION_WITNESS)
    [[nodiscard]] virtual bool allow_tick(
        const hyprimate::animation::SubmissionWitness &) noexcept {
        return true;
    }
    virtual void scope_retiring(const hyprimate::animation::ScopedContinuation &) noexcept {
    }
#endif
    [[nodiscard]] virtual bool detached_scope(
        const hyprimate::animation::ScopedContinuation &) const noexcept {
        return false;
    }
    [[nodiscard]] virtual bool plan_body(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::ScopedContinuation &,
        std::uint64_t) noexcept;
};

#if defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
class CHyprFenceContinuationOutput final : public CHyprContinuationBase {
  public:
    CHyprFenceContinuationOutput(
        void *plugin, CHyprWindowPort &port, hyprimate::animation::ContinuationBroker &broker);
    ~CHyprFenceContinuationOutput() override;

    [[nodiscard]] bool capable() const noexcept override;
    [[nodiscard]] bool install() noexcept override;
    void shutdown() noexcept override;
    void plan(const PHLMONITOR &,
        Render::CRenderContext &,
        hyprimate::shader::ContinuationPlanStage) noexcept override;
    void invalidate(const PHLMONITORREF &) noexcept override;
    void remove_monitor(const PHLMONITOR &) noexcept override;
    [[nodiscard]] bool needs_frame(hyprimate::animation::MonitorId) const noexcept override;
    [[nodiscard]] std::size_t ready_scopes(const hyprimate::animation::SubmissionWitness &,
        std::span<ReadyScope>) const noexcept override;
    void require_clean(const hyprimate::animation::SubmissionWitness &) noexcept override;
    [[nodiscard]] bool tag_transformer(
        const PHLWINDOWREF &, Render::IWindowTransformer *) noexcept override;
    void stage_owner(hyprimate::animation::Handle,
        const PHLWINDOWREF &,
        Render::CRenderContext &) noexcept override;
    std::optional<std::size_t> resolve_body_tokens(const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId,
        std::span<std::uint64_t>) const noexcept override;
    std::optional<hyprimate::shader::ContinuationOutputFacts> output_facts(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::SubmissionWitness &) const noexcept override;
    bool stage_screen(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::ScreenMaterial &) noexcept override;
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
    bool with_layer_target(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &,
        hyprimate::shader::ContinuationRender,
        void *) noexcept override;
    bool promote_layer(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::shader::ContinuationLayer &) noexcept override;
    bool begin_paint(const hyprimate::animation::SubmissionWitness &,
        std::uint64_t,
        const hyprimate::shader::ContinuationLayer &) noexcept override;
    bool accept_body(const hyprimate::animation::SubmissionWitness &,
        hyprimate::animation::WindowId) noexcept override;
    [[nodiscard]] std::optional<LowerSceneCrop> lower_scene(Render::CRenderContext &,
        const PHLWINDOWREF &,
        const hyprimate::Box &,
        const SP<Render::IFramebuffer> &) noexcept override;
    [[nodiscard]] std::optional<hyprimate::animation::ScreenRevision> committed_revision(
        const hyprimate::animation::ScopedContinuation &,
        const hyprimate::animation::CommitReceipt &) const noexcept override;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    std::optional<hyprimate::animation::ContinuationPacket> packet(
        const hyprimate::animation::ScreenTick &, std::size_t) const noexcept override;
    bool with_packet_bytes(const hyprimate::animation::ScreenTick &,
        hyprimate::animation::ContinuationPacketReader,
        void *) const noexcept override;
    std::optional<hyprimate::animation::ProducerNotice> notice(
        const hyprimate::animation::ScreenTick &, std::size_t) const noexcept override;
    bool account_placement(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::SubmissionWitness &,
        std::uint64_t,
        hyprimate::animation::PlacementResult) noexcept override;
    bool accept_screen_draw(const hyprimate::animation::ScreenTick &,
        const hyprimate::animation::SubmissionWitness &) noexcept override;
#endif

  private:
    [[nodiscard]] bool defer_interrupt(hyprimate::animation::WindowId) const noexcept override;
#ifdef HYPRIMATE_CONTINUATION_WITNESS
    [[nodiscard]] bool allow_tick(
        const hyprimate::animation::SubmissionWitness &) noexcept override;
    void scope_retiring(const hyprimate::animation::ScopedContinuation &) noexcept override;
    [[nodiscard]] bool detached_scope(
        const hyprimate::animation::ScopedContinuation &) const noexcept override;
    [[nodiscard]] bool plan_body(const hyprimate::animation::SubmissionWitness &,
        const hyprimate::animation::ScopedContinuation &,
        std::uint64_t) noexcept override;
#endif

    struct Fence;
    std::unique_ptr<Fence> m_fence;
};
#endif

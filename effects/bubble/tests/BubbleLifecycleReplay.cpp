#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/ContinuationHost.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/ContinuationBroker.hpp"
#include "window/bubble/BubblePackage.hpp"

namespace s = hyprimate::shader;
using namespace hyprimate;
namespace a = hyprimate::animation;
namespace {
    constexpr unsigned W = 160, H = 120, CW = 480, CH = 360;
    constexpr std::uint64_t ACQUIRE = 0x123456789abcdef0ULL, OPEN_SEED = 0x8537491abcULL,
                            CLOSE_SEED = 0x912582bcdULL;

    void require(bool value, const std::string &message) {
        if (!value) throw std::runtime_error(message);
    }
    void checked(bool value, std::string_view operation, const std::string &error) {
        if (!value) throw std::runtime_error(std::string(operation) + ": " + error);
    }
    void put(double (&v)[4], Box b) {
        v[0] = b.x;
        v[1] = b.y;
        v[2] = b.w;
        v[3] = b.h;
    }

    bool is_llvmpipe() {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        return renderer != nullptr &&
               std::string_view(renderer).find("llvmpipe") != std::string_view::npos;
    }

    golden_image::Tolerance golden_tolerance(bool software) {
        if (software) return {1, 0.01, 1, 0, false};
        // Empirically calibrated against NVIDIA RTX 2070 SUPER GLES 3.2 vs Mesa llvmpipe GLES 3.0
        // (measured worst: max=65, mean=0.2447, outliers(>8)=2391 / 172,800 px from thin-film
        // fract(sin(h)*43758.5453) marble noise phase shift in soap.glsl).
        return {72, 0.35, 8, 3000, false};
    }

    struct GoldenContext {
        std::filesystem::path dir;
        golden_image::Tolerance tolerance{};
        bool update = false;
        std::set<std::string> verified;

        void check(const std::string &stem, const std::vector<unsigned char> &pixels) {
            std::size_t covered = 0;
            for (std::size_t i = 3; i < pixels.size(); i += 4) covered += pixels[i] != 0;
            require(covered > 200,
                "golden " + stem + " has insufficient coverage: " + std::to_string(covered));
            const auto path = dir / (stem + ".png");
            require(golden_image::verify_or_update(
                        path, CW, CH, pixels.data(), tolerance, update, stem.c_str()),
                "golden mismatch for " + stem);
            verified.insert(stem);
        }
    };

    const char *golden_stem_for(int count, int scenario, float scale, unsigned tick) {
        if (scale == 1.0F) {
            if (count == 140 && scenario == 0 && tick == 36) return "lifecycle-open-formation";
            if (count == 160 && scenario == 0 && tick == 24) return "lifecycle-open-extreme";
            if (count == 140 && scenario == 1 && tick == 10) return "lifecycle-close-curl";
            if (count == 140 && scenario == 2 && tick == 19)
                return "lifecycle-open-close-interrupt";
            if (count == 140 && scenario == 3 && tick == 14) return "lifecycle-move-soap";
            if (count == 140 && scenario == 3 && tick == 34)
                return "lifecycle-move-close-interrupt";
            if (count == 160 && scenario == 3 && tick == 14) return "lifecycle-move-extreme";
            if (count == 0 && scenario == 3 && tick == 14) return "lifecycle-move-opaque";
            if (count == 140 && scenario == 6 && tick == 55) return "lifecycle-long-close-tail";
        } else if (scale == 1.25F && count == 140 && scenario == 3 && tick == 14) {
            return "lifecycle-move-scale125";
        }
        return nullptr;
    }

    // Private offscreen fixture; these receipts do not claim native compositor submission.
    struct ContinuationFixture final : s::ContinuationHost {
        a::ContinuationBroker broker;
        a::ScopeKey scope{a::ScopeKind::Regular, 2};
        a::ProducerKey producer{1, 11, 0, 1};
        a::ScopedContinuation aggregate{{11, 0, {1, 1}}, scope};
        a::ContinuationLimits limits;
        std::vector<a::RecordLane> lanes;
        a::SubmissionWitness witness{};
        bool scope_reserved = false;
        explicit ContinuationFixture(const s::ContinuationDeclaration &decl)
            : limits(decl.limits), lanes(decl.lanes) {
            require(broker.reserve_producer(
                        producer, 0, a::PublicationKind::AcceptedOwnerDraw, limits, lanes),
                "reserve producer");
        }
        void acquire(std::uint64_t tick) {
            witness = {};
            witness.output = aggregate.key.output;
            witness.serial = witness.model_frame = tick;
            witness.exclusion_epoch = 3;
            witness.physical_output = 4;
            witness.swapchain = 5;
            witness.buffer = 6 + tick;
            witness.renderbuffer = 7 + tick;
            witness.regular_workspace = 2;
            witness.scene_resources = 8;
            witness.context = 9;
            witness.backend = 10;
            witness.egl_owner = 11;
            witness.primary_pass = 12;
            witness.main_fb = 13;
            witness.main_color = 14;
            witness.out_fb = 15;
            witness.logical_width = 1280;
            witness.logical_height = 960;
            witness.scale = 1;
            witness.width = 1280;
            witness.height = 960;
            witness.time = a::Clock::now();
            require(broker.acquire_submission(witness, {true, false, true}),
                "acquire synthetic submission");
            if (!scope_reserved) {
                require(broker.reserve_scope(aggregate, limits), "reserve continuation scope");
                scope_reserved = true;
            }
            if (broker.scope_needs_tick(aggregate, witness)) {
                auto t = broker.begin_output_tick(aggregate, witness, witness.time, true);
                require(t && broker.stage_screen(*t, {0, {}, false}) &&
                            broker.accept_screen_draw(*t, witness),
                    "consume prior continuation packets");
            }
        }
        void finish(std::span<const a::StagedContinuation> staged,
            float progress,
            std::uint64_t seed,
            bool close) {
            for (const auto &item : staged)
                require(broker.accept_owner({item,
                            witness,
                            scope,
                            close ? a::OwnerDrawProof::FinalRetainedComposite
                                  : a::OwnerDrawProof::FinalMappedBody,
                            progress,
                            seed,
                            true}),
                    "accept synthetic owner receipt");
            require(broker.seal_collection(witness) &&
                        broker.composed({witness, witness.serial + 100, {}}) &&
                        broker.commit_result({witness, witness.serial + 100, true}),
                "commit synthetic submission");
        }
        std::optional<s::ContinuationReservation> prepare_advance(a::Handle,
            const std::shared_ptr<s::WindowProgram> &,
            a::PublicationKind,
            std::uint64_t) noexcept override {
            return {};
        }
        bool reserve_producer(a::Handle, a::ProducerKey, std::uint8_t) noexcept override {
            return false;
        }
        bool reserve_scope(const a::ScopedContinuation &s) noexcept override {
            return broker.reserve_scope(s, limits);
        }
        std::optional<a::StagedContinuation> stage_records(a::Handle,
            a::ProducerKey p,
            std::uint8_t d,
            a::OwnerRevision r,
            a::ProducerSample sample,
            std::uint16_t n,
            std::span<const std::byte> bytes,
            a::WindowId,
            float) noexcept override {
            return broker.stage_records(p, d, r, sample, n, bytes);
        }
        std::optional<a::StagedContinuation> adopt_staged(a::Handle,
            a::ProducerKey,
            std::uint8_t,
            a::OwnerRevision,
            a::ProducerSample,
            std::uint16_t,
            a::ReservedBlock &&,
            a::ReservedBlock &,
            a::WindowId,
            float,
            std::uint64_t) noexcept override {
            return {};
        }
        bool discard_staged(const a::StagedContinuation &s) noexcept override {
            return broker.discard_staged(s);
        }
        bool bind_publication_receipt(const a::StagedContinuation &s,
            std::shared_ptr<a::PublicationReceipt> r,
            std::uint64_t id) noexcept override {
            return broker.bind_publication_receipt(s, std::move(r), id);
        }
        bool publish_notice(const a::ProducerNotice &n) noexcept override {
            return broker.publish_notice(n);
        }
        bool seal_collection(const a::SubmissionWitness &w) noexcept override {
            return broker.seal_collection(w);
        }
        std::optional<a::ScreenTick> begin_output_tick(const a::ScopedContinuation &s,
            const a::SubmissionWitness &w,
            a::Clock::time_point t,
            bool v) noexcept override {
            return broker.begin_output_tick(s, w, t, v);
        }
        std::optional<std::uint64_t> resolve_producer_token(
            const a::ScopedContinuation &, a::ProducerKey) const noexcept override {
            return {};
        }
        std::optional<std::size_t> resolve_body_tokens(const a::SubmissionWitness &,
            a::WindowId,
            std::span<std::uint64_t>) const noexcept override {
            return {};
        }
        std::optional<s::ContinuationOutputFacts> output_facts(
            const a::ScopedContinuation &, const a::SubmissionWitness &) const noexcept override {
            return {};
        }
        std::optional<a::ContinuationPacket> packet(
            const a::ScreenTick &t, std::size_t i) const noexcept override {
            return broker.packet(t, i);
        }
        bool with_packet_bytes(const a::ScreenTick &t,
            a::ContinuationPacketReader r,
            void *p) const noexcept override {
            return broker.with_packet_bytes(t, r, p);
        }
        std::optional<a::ProducerNotice> notice(
            const a::ScreenTick &t, std::size_t i) const noexcept override {
            return broker.notice(t, i);
        }
        bool stage_screen(const a::ScreenTick &t, const a::ScreenMaterial &m) noexcept override {
            return broker.stage_screen(t, m);
        }
        bool account_placement(const a::ScreenTick &t,
            const a::SubmissionWitness &w,
            std::uint64_t p,
            a::PlacementResult r) noexcept override {
            return broker.account_placement(t, w, p, r);
        }
        bool accept_screen_draw(
            const a::ScreenTick &t, const a::SubmissionWitness &w) noexcept override {
            return broker.accept_screen_draw(t, w);
        }
        bool reject_screen(
            const a::ScreenTick &t, const a::SubmissionWitness &w) noexcept override {
            return broker.reject_screen(t, w);
        }
        std::optional<a::CommittedScreen> replay(
            const a::ScopedContinuation &s, const a::SubmissionWitness &w) const noexcept override {
            return broker.replay(s, w);
        }
        void retire_scope(const a::ScopedContinuation &s) noexcept override {
            broker.retire_scope(s);
        }
        bool with_post_wallpaper(const a::SubmissionWitness &,
            const s::PostWallpaperRequest &,
            s::PostWallpaperRender,
            void *) noexcept override {
            return false;
        }
        bool queue(const a::SubmissionWitness &,
            s::ContinuationPlanStage,
            std::uint64_t) noexcept override {
            return false;
        }
        std::optional<s::ContinuationLayer> acquire_layer(const a::SubmissionWitness &,
            const a::ScopedContinuation &,
            a::ScreenRevision,
            std::uint64_t,
            std::uint32_t,
            std::uint32_t,
            const s::ContinuationGeometry &) noexcept override {
            return {};
        }
        bool with_layer_target(const a::SubmissionWitness &,
            const s::ContinuationLayer &,
            s::ContinuationRender,
            void *) noexcept override {
            return false;
        }
        bool promote_layer(
            const a::SubmissionWitness &, const s::ContinuationLayer &) noexcept override {
            return false;
        }
        void release_layer(const s::ContinuationLayer &) noexcept override {
        }
        bool begin_paint(const a::SubmissionWitness &,
            std::uint64_t,
            const s::ContinuationLayer &) noexcept override {
            return false;
        }
        bool accept_body(const a::SubmissionWitness &, a::WindowId) noexcept override {
            return false;
        }
    };

    GLuint texture(unsigned w, unsigned h, const void *data = nullptr) {
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        return t;
    }

    struct Target {
        GLuint tex = texture(CW, CH), fbo = 0;
        Target() {
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            require(
                glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");
        }
        ~Target() {
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &tex);
        }
        void bind() const {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glViewport(0, 0, CW, CH);
        }
        std::vector<unsigned char> pixels() const {
            std::vector<unsigned char> p(CW * CH * 4);
            bind();
            glReadPixels(0, 0, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
            return p;
        }
    };

    void replay(s::Package package,
        GoldenContext &golden,
        GLuint image,
        int count,
        int scenario,
        float scale = 1,
        GLuint shape_texture = 0) {
        const int shape = count == 0 ? 0 : count == 140 ? 1 : 2;
        const int extreme = count == 0 ? 0 : count == 160 ? 1 : -1;
        auto config = std::string("{\"open_count\":") + std::to_string(count) +
                      ",\"movement_shape\":" + std::to_string(shape);
        if (extreme == 0)
            config +=
                R"(,"movement_strength":0.5,"movement_microbubbles":0,"movement_trail":0,"movement_roundness":0,"movement_shape_speed":6000,"movement_transparency":0,"open_birth_rate":0.25,"open_buoyancy":0,"open_damping":0.5,"open_growth_variation":0,"open_interaction":0.25,"open_linger":0,"open_size_variation":0)";
        if (extreme == 1)
            config +=
                R"(,"movement_strength":1.5,"movement_microbubbles":1,"movement_trail":1,"movement_roundness":1,"movement_shape_speed":100,"movement_transparency":1,"open_birth_rate":2,"open_buoyancy":2,"open_damping":2,"open_growth_variation":1,"open_interaction":2,"open_linger":1,"open_size_variation":1)";
        config += "}";
        auto values = s::parameter_values(package, config);
        require(bool(values), values ? "" : values.error());
        require(package.continuations.size() == 1, "Bubble continuation missing");
        ContinuationFixture continuation(package.continuations[0]);
        s::Program program;
        std::string error;
        checked(program.initialize_window(std::move(package), *values, error, eglGetProcAddress),
            "initialize",
            error);
        const unsigned sourceWidth = static_cast<unsigned>(W * scale),
                       sourceHeight = static_cast<unsigned>(H * scale);
        const double left = (CW - sourceWidth) * .5, top = (CH - sourceHeight) * .5;
        s::Instance instance;
        checked(instance.initialize(program, sourceWidth, sourceHeight, error), "instance", error);
        instance.profile_wasm(true);
        const Target actual{};
        const s::Source source{image, sourceWidth, sourceHeight};
        s::Target target{actual.fbo, actual.tex, CW, CH};
        target.domain = {float(-left / sourceWidth),
            float(-top / sourceHeight),
            float(CW) / sourceWidth,
            float(CH) / sourceHeight};
        target.clear_before_render = true;
        target.private_output = s::PrivateOutput{CW, CH, CW * CH * 4};
        std::optional<Target> matte;
        if (shape_texture) matte.emplace();
        const s::Source shapeSource{shape_texture, sourceWidth, sourceHeight};
        unsigned peak_matte = 0, last_matte = 0, close_matte_frames = 0;
        Bubble bubble;
        bubble.seed_motion(ACQUIRE);
        BubbleFormationParams formation{};
        formation.count = count;
        BubbleMotionParams movement{.strength = .65,
            .microbubbles = .5,
            .trail = .5,
            .roundness = 1,
            .shape = static_cast<BubbleShape>(shape),
            .shape_speed = 1200,
            .transparency = .88};
        // Scenario 4 hands a landed opening to motion before interrupting it with Close.
        if (extreme == 0) {
            formation.birth_rate = .25;
            formation.buoyancy = 0;
            formation.damping = .5;
            formation.growth_variation = 0;
            formation.interaction = .25;
            formation.linger = 0;
            formation.size_variation = 0;
            movement.strength = .5;
            movement.microbubbles = 0;
            movement.trail = 0;
            movement.roundness = 0;
            movement.shape_speed = 6000;
            movement.transparency = 0;
        } else if (extreme == 1) {
            formation.birth_rate = 2;
            formation.buoyancy = 2;
            formation.damping = 2;
            formation.growth_variation = 1;
            formation.interaction = 2;
            formation.linger = 1;
            formation.size_variation = 1;
            movement.strength = 1.5;
            movement.microbubbles = 1;
            movement.trail = 1;
            movement.roundness = 1;
            movement.shape_speed = 100;
            movement.transparency = 1;
        }
        unsigned event = (scenario == 1 || scenario == 6) ? HyprimateClose
                         : scenario == 3                  ? HyprimateMove
                                                          : HyprimateOpen;
        const auto closeSeed = scenario == 6 ? std::uint64_t{19} : CLOSE_SEED;
        const double closeDuration = scenario == 6 ? 2.0 : .42;
        double x = 200, y = 160;
        unsigned previous = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        unsigned frames = 0, move_start = 0;
        bool first = true, visible = false, curl = false, sheet_tail = false, particles = false;
        for (unsigned tick = 1; tick <= 140; ++tick) {
            const auto label = "count=" + std::to_string(count) +
                               " scenario=" + std::to_string(scenario) +
                               " tick=" + std::to_string(tick);
            if (scenario == 4 && event == HyprimateOpen && bubble.landed()) {
                previous = event;
                event = HyprimateMove;
                first = true;
                move_start = tick;
            }
            if ((scenario == 2 && tick == 18) || (scenario == 3 && tick == 25) ||
                (scenario == 4 && move_start && tick == move_start + 24)) {
                previous = event;
                event = HyprimateClose;
                first = true;
            }
            HyprimateWindowObservationV1 o{};
            o.tick = tick;
            o.acquisition_seed = ACQUIRE;
            o.event_seed = event == HyprimateClose ? closeSeed : OPEN_SEED;
            o.event = event;
            o.previous_event = previous;
            o.phase = HyprimateWindowObserve;
            o.flags = HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                      HyprimateWindowWorkspaceVisible;
            if (event == HyprimateClose) o.flags |= HyprimateWindowDying;
            if (first)
                o.flags |=
                    HyprimateWindowEventEntry | (previous != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT
                                                        ? HyprimateWindowRetainedEventEntry
                                                        : 0);
            o.delta_s = first && event != HyprimateMove              ? 0
                        : scenario == 5 && (tick == 2 || tick == 20) ? .25
                                                                     : 1. / 60;
            o.event_elapsed_s = tick / 60.;
            o.requested_duration_s = event == HyprimateClose ? closeDuration : 1.;
            o.scale = scale;
            const Box old{x, y, W, H};
            if (event == HyprimateMove) {
                const bool forward = scenario == 4 ? tick < move_start + 12 : tick < 13;
                x += forward ? 4 : -3;
                y += forward ? 1 : -.7;
                o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                                 (count == 0 ? 0 : HyprimateWindowLayoutAnimated);
                put(o.motion_from_body, old);
                put(o.motion_from_capture, old);
                put(o.motion_body, {x, y, W, H});
                put(o.motion_capture, {x, y, W, H});
                o.sample_s = 1. / 60;
            }
            const Box current{x, y, W, H};
            put(o.body, current);
            put(o.capture, current);
            put(o.goal_body, current);
            put(o.rest_capture, current);
            put(o.screen, {0, 0, 1280, 960});
            put(o.work_area, {0, 0, 1280, 960});
            if (first && event == HyprimateOpen)
                bubble.begin(Transition::Open, {1}, OPEN_SEED, {W, H}, formation);
            if (first && event == HyprimateClose)
                bubble.begin(Transition::Close, {closeDuration}, closeSeed, {W, H});
            if (event == HyprimateClose)
                bubble.advance(o.delta_s);
            else {
                if (event == HyprimateMove && (!bubble.active() || bubble.landed()))
                    bubble.drive({x - old.x, y - old.y}, count != 0);
                bubble.advance(o.delta_s, {W, H}, {-W * .5, -H * .5, W, H}, movement);
                bubble.clear_emissions();
            }
            HyprimateWindowStepResultV1 step{};
            checked(instance.observe_window(o, *values, step, error), "observe " + label, error);
            const bool running = bubble.active() || (event != HyprimateClose && bubble.stirred());
            require(step.status == (running ? HyprimateWindowDraw : HyprimateWindowComplete),
                "completion differs " + label);
            if (!running) break;
            o.phase = HyprimateWindowProject;
            o.delta_s = 0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = o.event_seed;
            frame.event = static_cast<s::Event>(event);
            frame.width = W;
            frame.height = H;
            frame.scale = scale;
            continuation.acquire(tick);
            std::array<a::StagedContinuation, 1> staged{};
            HyprimateContinuationObserveGeometryV1 geometry{};
            std::copy(std::begin(o.capture), std::end(o.capture), geometry.capture);
            std::copy(std::begin(o.body), std::end(o.body), geometry.body);
            const float progress = std::min(1.F, float(tick) / 140.F);
            s::ContinuationIngress ingress{continuation,
                {},
                continuation.producer,
                {tick},
                {tick},
                1,
                progress,
                staged,
                0,
                o.event_seed,
                true,
                1,
                geometry};
            checked(instance.project_window_with_continuations(o, frame, ingress, error),
                "project " + label,
                error);
            bubble_package::Packet expected{};
            bubble_package::project(bubble, {W, H}, scale, expected);
            curl |= expected.curl_vertices > 0;
            particles |= expected.particle_count > 0;
            for (unsigned run = 0; run < static_cast<unsigned>(expected.curls.meta[0]); ++run)
                sheet_tail |= expected.curls.runs[run * 5 + 1][0] > 0 &&
                              expected.curls.runs[run * 5 + 1][3] == 0;
            const auto *pose = instance.window_pose(s::WindowPoseSelection::Staged);
            require(pose, "missing pose");
            const std::array<double, 4> bounds{
                expected.bounds.x, expected.bounds.y, expected.bounds.w, expected.bounds.h};
            for (unsigned j = 0; j < 4; ++j)
                require(std::abs(pose->pose.bounds[j] - bounds[j]) < .01,
                    "pose mismatch " + label + " lane=" + std::to_string(j) +
                        " guest=" + std::to_string(pose->pose.bounds[j]) +
                        " oracle=" + std::to_string(bounds[j]));
            if (matte && event == HyprimateClose) {
                const s::WindowMatteTarget pair{matte->fbo, matte->tex, &shapeSource};
                checked(instance.render_window_pair(
                            source, target, s::WindowDrawMode::Owner, tick, &pair, error),
                    "render pair " + label,
                    error);
                const auto mask = matte->pixels();
                last_matte = 0;
                for (std::size_t i = 0; i < mask.size(); i += 4) last_matte += mask[i];
                peak_matte = std::max(peak_matte, last_matte);
                ++close_matte_frames;
            } else
                checked(
                    instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "render " + label,
                    error);
            continuation.finish(std::span(staged).first(ingress.count),
                progress,
                o.event_seed,
                event == HyprimateClose);
            const auto output = actual.pixels();
            for (std::size_t i = 3; i < output.size(); i += 4) visible |= output[i] != 0;
            // Verify every package-rendered pixel stays within the projected bounds.
            for (unsigned py_idx = 0; py_idx < CH; ++py_idx)
                for (unsigned px_idx = 0; px_idx < CW; ++px_idx) {
                    if (!output[(py_idx * CW + px_idx) * 4 + 3]) continue;
                    const double px = (double(px_idx) + .5 - left) / scale,
                                 py = (double(py_idx) + .5 - top) / scale;
                    if (!(px >= bounds[0] - 1 && py >= bounds[1] - 1 &&
                            px <= bounds[0] + bounds[2] + 1 && py <= bounds[1] + bounds[3] + 1)) {
                        throw std::runtime_error(
                            "package raster escaped bounds " + label +
                            " pixel=" + std::to_string(px) + "," + std::to_string(py) +
                            " box=" + std::to_string(bounds[0]) + "," + std::to_string(bounds[1]) +
                            "," + std::to_string(bounds[2]) + "," + std::to_string(bounds[3]));
                    }
                }
            if (const char *stem = golden_stem_for(count, scenario, scale, tick))
                golden.check(stem, output);
            const auto uploads = instance.statistics().upload_bytes,
                       calls = instance.wasm_statistics().host_calls;
            checked(instance.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
                "replay " + label,
                error);
            require(instance.statistics().upload_bytes == uploads &&
                        instance.wasm_statistics().host_calls == calls,
                "replay changed state");
            require(output == actual.pixels(), "replay output differed " + label);
            ++frames;
            first = false;
        }
        require(frames > 10 && visible && (scenario != 4 || move_start),
            "insufficient lifecycle coverage");
        if (matte) {
            require(close_matte_frames > 2, "insufficient Close matte samples");
            if (scenario == 1)
                require(peak_matte == 0, "from-rest Close added a blur matte");
            else
                require(peak_matte > 0 && last_matte < peak_matte / 2,
                    "interrupted Close did not add and fade blur coverage");
        }
        if (scenario == 1)
            require(curl && particles, "fresh Close did not exercise curl and particles");
        if (scenario == 6) require(sheet_tail, "long Close did not exercise a late detached sheet");
        std::fprintf(stderr,
            "passed count=%d scenario=%d scale=%.2f frames=%u\n",
            count,
            scenario,
            scale,
            frames);
    }

    // Verifies live lower-scene refraction and transparency semantics on the production package.
    void test_backdrop_refraction(
        const s::Package &package_template, GoldenContext &golden, GLuint window_tex) {
        std::vector<unsigned char> scene_data(CW * CH * 4);
        std::vector<unsigned char> dark_data(CW * CH * 4, 0);
        std::vector<unsigned char> alt_window_data(W * H * 4);
        for (unsigned y = 0; y < CH; ++y)
            for (unsigned x = 0; x < CW; ++x) {
                const auto i = (y * CW + x) * 4;
                scene_data[i] = static_cast<unsigned char>(25 + (x * 200) / CW);
                scene_data[i + 1] = static_cast<unsigned char>(25 + (y * 200) / CH);
                scene_data[i + 2] = (x > CW / 2 && y > CH / 3) ? 220 : 30;
                scene_data[i + 3] = 255;
                dark_data[i + 3] = 255;
            }
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x) {
                const auto i = (y * W + x) * 4;
                alt_window_data[i] = 20;
                alt_window_data[i + 1] = 160;
                alt_window_data[i + 2] = 40;
                alt_window_data[i + 3] = 255;
            }
        const GLuint scene_tex = texture(CW, CH, scene_data.data());
        const GLuint dark_tex = texture(CW, CH, dark_data.data());
        const GLuint alt_window_tex = texture(W, H, alt_window_data.data());
        struct Cleanup {
            std::array<GLuint, 3> tex;
            ~Cleanup() {
                glDeleteTextures(static_cast<GLsizei>(tex.size()), tex.data());
            }
        } cleanup{{scene_tex, dark_tex, alt_window_tex}};

        const auto render_move_frame = [&](double transparency, GLuint win, GLuint backdrop) {
            auto package = package_template;
            const auto config =
                std::string(
                    R"({"open_count":140,"movement_shape":2,"movement_strength":1.5,"movement_roundness":1,"movement_shape_speed":100,"movement_transparency":)") +
                std::to_string(transparency) + "}";
            auto values = s::parameter_values(package, config);
            require(bool(values), "backdrop parameter values");
            s::Program program;
            std::string error;
            checked(
                program.initialize_window(std::move(package), *values, error, eglGetProcAddress),
                "backdrop program",
                error);
            s::Instance instance;
            checked(instance.initialize(program, W, H, error), "backdrop instance", error);
            const double left = (CW - W) * .5, top = (CH - H) * .5;
            double x = 200, y = 160;
            for (unsigned tick = 1; tick <= 14; ++tick) {
                HyprimateWindowObservationV1 o{};
                o.tick = tick;
                o.acquisition_seed = ACQUIRE;
                o.event_seed = OPEN_SEED;
                o.event = HyprimateMove;
                o.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
                o.phase = HyprimateWindowObserve;
                o.flags = HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                          HyprimateWindowWorkspaceVisible |
                          (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                o.delta_s = 1. / 60;
                o.event_elapsed_s = tick / 60.;
                o.requested_duration_s = 1.;
                o.scale = 1.;
                const Box old{x, y, W, H};
                const bool forward = tick < 13;
                x += forward ? 4 : -3;
                y += forward ? 1 : -.7;
                o.motion_flags = HyprimateWindowMotionSample | HyprimateWindowTranslated |
                                 HyprimateWindowLayoutAnimated;
                put(o.motion_from_body, old);
                put(o.motion_from_capture, old);
                put(o.motion_body, {x, y, W, H});
                put(o.motion_capture, {x, y, W, H});
                o.sample_s = 1. / 60;
                const Box current{x, y, W, H};
                put(o.body, current);
                put(o.capture, current);
                put(o.goal_body, current);
                put(o.rest_capture, current);
                put(o.screen, {0, 0, 1280, 960});
                put(o.work_area, {0, 0, 1280, 960});
                HyprimateWindowStepResultV1 step{};
                checked(
                    instance.observe_window(o, *values, step, error), "backdrop observe", error);
                require(step.status == HyprimateWindowDraw, "backdrop expected draw");
                if (tick == 14) {
                    o.phase = HyprimateWindowProject;
                    o.delta_s = 0;
                    s::Frame frame{};
                    frame.tick = tick;
                    frame.seed = o.event_seed;
                    frame.event = s::Event::Move;
                    frame.width = W;
                    frame.height = H;
                    frame.scale = 1;
                    checked(instance.project_window(o, frame, error), "backdrop project", error);
                }
            }
            const Target out{};
            s::Source src{win, W, H};
            src.lower_scene = backdrop;
            src.lower_scene_uv = {float(left / CW), float(top / CH), float(W) / CW, float(H) / CH};
            s::Target target{out.fbo, out.tex, CW, CH};
            target.domain = {float(-left / W), float(-top / H), float(CW) / W, float(CH) / H};
            target.clear_before_render = true;
            target.private_output = s::PrivateOutput{CW, CH, CW * CH * 4};
            checked(instance.render_window(src, target, s::WindowDrawMode::Owner, 14, error),
                "backdrop render",
                error);
            return out.pixels();
        };

        const auto translucent_scene = render_move_frame(0.88, window_tex, scene_tex);
        const auto translucent_dark = render_move_frame(0.88, window_tex, dark_tex);
        const auto translucent_alt = render_move_frame(0.88, alt_window_tex, scene_tex);
        const auto opaque_scene = render_move_frame(0.0, window_tex, scene_tex);
        const auto opaque_dark = render_move_frame(0.0, window_tex, dark_tex);

        // Translucent bubble must refract the backdrop without altering its alpha silhouette.
        std::size_t backdrop_diff_pixels = 0, window_diff_pixels = 0;
        for (std::size_t i = 0; i < translucent_scene.size(); i += 4) {
            require(translucent_scene[i + 3] == translucent_dark[i + 3],
                "backdrop changed bubble silhouette alpha");
            const int db = std::abs(int(translucent_scene[i]) - int(translucent_dark[i])) +
                           std::abs(int(translucent_scene[i + 1]) - int(translucent_dark[i + 1])) +
                           std::abs(int(translucent_scene[i + 2]) - int(translucent_dark[i + 2]));
            const int dw = std::abs(int(translucent_scene[i]) - int(translucent_alt[i])) +
                           std::abs(int(translucent_scene[i + 1]) - int(translucent_alt[i + 1])) +
                           std::abs(int(translucent_scene[i + 2]) - int(translucent_alt[i + 2]));
            if (db > 12) ++backdrop_diff_pixels;
            if (dw > 12) ++window_diff_pixels;
        }
        require(backdrop_diff_pixels > 500, "translucent moving bubble did not refract backdrop");
        require(window_diff_pixels > 500, "translucent moving bubble lost window content");
        require(opaque_scene == opaque_dark, "opaque moving bubble leaked backdrop pixels");

        golden.check("lifecycle-move-backdrop", translucent_scene);
    }

    void malformed(s::Package package) {
        auto values = s::parameter_values(package);
        require(bool(values), "default values");
        s::Program program;
        std::string error;
        checked(program.initialize_window(std::move(package), *values, error, eglGetProcAddress),
            "malformed fixture program",
            error);
        for (unsigned bad = 0; bad < 3; ++bad) {
            s::Instance instance;
            require(instance.initialize(program, W, H, error), "malformed fixture instance");
            HyprimateWindowObservationV1 input{};
            input.tick = 1;
            input.event = HyprimateOpen;
            input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
            input.phase = HyprimateWindowObserve;
            input.flags = HyprimateWindowEventEntry | HyprimateWindowOpenEnabled |
                          HyprimateWindowWorkspaceVisible;
            input.scale = 1;
            input.requested_duration_s = 1;
            put(input.body, {200, 160, W, H});
            put(input.capture, {200, 160, W, H});
            put(input.goal_body, {200, 160, W, H});
            put(input.rest_capture, {200, 160, W, H});
            put(input.screen, {0, 0, 1280, 960});
            put(input.work_area, {0, 0, 1280, 960});
            if (bad == 0) input.delta_s = std::numeric_limits<double>::quiet_NaN();
            if (bad == 1) input.flags |= 1U << 31;
            if (bad == 2) input.scale = std::numeric_limits<double>::infinity();
            HyprimateWindowStepResultV1 result{};
            require(!instance.observe_window(input, *values, result, error),
                "malformed observation accepted");
        }
    }
}  // namespace

int main(int argc, char *const *argv) try {
    std::string package_path;
    bool es30 = false, nvidia = false, update_golden = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--require-es30")
            es30 = true;
        else if (arg == "--require-nvidia")
            nvidia = true;
        else if (arg == "--update-golden")
            update_golden = true;
        else if (package_path.empty())
            package_path = std::string(arg);
        else
            return 2;
    }
    if (package_path.empty()) return 2;
    const gl_harness::CContext context(CW, CH);
    require(context.valid(), "EGL unavailable");
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    std::printf(
        "GL_VERSION=%s GL_RENDERER=%s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    require(!es30 || (major == 3 && minor == 0), "actual GLES 3.0 required");
    if (nvidia) {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        require(renderer && std::string_view(renderer).find("NVIDIA") != std::string_view::npos &&
                    (major > 3 || (major == 3 && minor >= 2)),
            "actual NVIDIA GLES 3.2 required");
    }
    auto package = s::load_package(package_path);
    require(bool(package), package ? "" : package.error());
    GoldenContext golden{
        std::filesystem::path(HYPRIMATE_GOLDEN_DIR),
        golden_tolerance(is_llvmpipe()),
        update_golden,
        {},
    };
    malformed(*package);
    GLuint base_image = 0;
    for (const float scale : {1.F, 1.25F, .75F}) {
        const unsigned width = static_cast<unsigned>(W * scale),
                       height = static_cast<unsigned>(H * scale);
        std::vector<unsigned char> data(width * height * 4);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                const auto i = (y * width + x) * 4;
                data[i] = x % 256;
                data[i + 1] = y % 256;
                data[i + 2] = (x + y) % 256;
                data[i + 3] = 255;
            }
        const GLuint image = texture(width, height, data.data());
        if (scale == 1) {
            base_image = image;
            const GLuint shapeTexture = texture(width, height, data.data());
            for (const int count : {0, 140, 160})
                for (int scenario = 0; scenario < 5; ++scenario)
                    replay(*package,
                        golden,
                        image,
                        count,
                        scenario,
                        scale,
                        count == 0 && scenario > 0 ? shapeTexture : 0);
            glDeleteTextures(1, &shapeTexture);
            replay(*package, golden, image, 140, 6, scale);
            test_backdrop_refraction(*package, golden, image);
        } else
            replay(*package, golden, image, 140, 3, scale);
        if (scale != 1) glDeleteTextures(1, &image);
    }
    // Exercise bounded catch-up last so all independent raster cases report before a fuel trap.
    for (const int count : {0, 140, 160}) replay(*package, golden, base_image, count, 5);
    glDeleteTextures(1, &base_image);
    require(golden.verified.size() == 11,
        "expected 11 golden checkpoints, verified " + std::to_string(golden.verified.size()));
    std::puts("Bubble lifecycle golden/package replay passed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}

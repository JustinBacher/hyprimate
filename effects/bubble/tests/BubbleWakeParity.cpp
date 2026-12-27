// Bubble screen-wake package verification: reviewed golden images, CPU wake bounds parity,
// ContinuationBroker/ContinuationConsumer lifecycle, and layer footprint checks.
//
// Runs offscreen on a real GLES context, driving the Bubble screen guest through the broker,
// ContinuationConsumer, and real pooled GL layers, then blitting the consumer's clip rectangles
// onto the output framebuffer and validating against reviewed golden PNGs and BubbleWake bounds.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/ContinuationConsumer.hpp"
#include "shader/ContinuationHost.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/ContinuationBroker.hpp"
#include "window/bubble/BubbleScreen.hpp"
#include "window/bubble/BubbleWake.hpp"

namespace s = hyprimate::shader;
namespace a = hyprimate::animation;
namespace bs = hyprimate::bubble_screen;
using hyprimate::BubbleWake;

namespace {
    bool g_verbose = false, g_mirror_drops = false;
    constexpr float TICK = 1.0F / 60.0F;
    constexpr std::uint64_t STREAM_SEED = 17, PRODUCER_TOKEN = 7;

    void require(bool ok, const std::string &message) {
        if (!ok) throw std::runtime_error(message);
    }

    bool is_llvmpipe() {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        return renderer != nullptr &&
               std::string_view(renderer).find("llvmpipe") != std::string_view::npos;
    }

    golden_image::Tolerance golden_tolerance(bool software) {
        if (software) return {1, 0.01, 1, 0, false};
        // Empirically calibrated against NVIDIA RTX 2070 SUPER GLES 3.2 vs Mesa llvmpipe GLES 3.0
        // (measured worst: max=43, mean=0.0617, outliers(>8)=2447 / 691,200 px from thin-film
        // fract(sin(h)*43758.5453) noise phase shift in screen-film.frag).
        return {52, 0.10, 8, 3000, false};
    }

    struct Image {
        GLuint texture = 0, framebuffer = 0;
        unsigned width = 0, height = 0;
        Image() = default;
        Image(unsigned w, unsigned h) : width(w), height(h) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            require(
                glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");
        }
        Image(const Image &) = delete;
        Image &operator=(const Image &) = delete;
        Image(Image &&o) noexcept {
            *this = std::move(o);
        }
        Image &operator=(Image &&o) noexcept {
            std::swap(texture, o.texture);
            std::swap(framebuffer, o.framebuffer);
            std::swap(width, o.width);
            std::swap(height, o.height);
            return *this;
        }
        ~Image() {
            if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
            if (texture) glDeleteTextures(1, &texture);
        }
        void clear() const {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            glViewport(0, 0, width, height);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        std::vector<unsigned char> pixels() const {
            std::vector<unsigned char> p(std::size_t{width} * height * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
            return p;
        }
    };

    // Records one scenario frame: what the owner staged and what flags end it.
    struct Frame {
        std::vector<bs::Record> records;
        bool last = false;
    };
    struct Scenario {
        std::string name;
        unsigned width = 640, height = 480;
        float scale = 1;
        std::vector<Frame> frames;
        unsigned tail = 90;  // frames simulated after the last owner record
        std::vector<unsigned> compare_at;  // frame offsets after the last record
    };

    bs::Record trail(
        float ox, float oy, float x, float y, float vx, float vy, float width, bool last) {
        bs::Record r{};
        r.kind = unsigned(bs::Kind::Trail);
        r.strand = 1;
        r.origin = {ox, oy};
        r.position = {x, y};
        r.velocity = {vx, vy};
        r.width = width;
        r.thickness = 600;
        r.duration = 2;
        r.flags = last ? unsigned(bs::Last) : 0U;
        return r;
    }
    bs::Record release(float ox, float oy, float x, float y, float seed) {
        bs::Record r{};
        r.kind = unsigned(bs::Kind::Release);
        r.origin = {ox, oy};
        r.position = {x, y};
        r.anchor = {x - 4, y};
        r.velocity = {6, 1};
        r.radius = 5;
        r.thickness = 500;
        r.seed = seed;
        r.attach = .6F;
        r.life = 2;
        r.squash = {.1F, 0};
        r.duration = 2;
        return r;
    }

    std::vector<Scenario> scenarios() {
        std::vector<Scenario> out;
        const auto straight =
            [](std::string name, float scale, float ox, float oy, unsigned count, float step) {
                Scenario sc;
                sc.name = std::move(name);
                sc.scale = scale;
                sc.compare_at = {6, 40};
                for (unsigned i = 0; i < count; ++i) {
                    std::vector<bs::Record> frame{trail(ox,
                        oy,
                        float(i) * step,
                        40 * std::sin(float(i) * .12F),
                        10,
                        2,
                        5,
                        i + 1 == count)};
                    if (i == 4)
                        frame.push_back(release(ox, oy, float(i) * step, float(i % 2), .3F));
                    sc.frames.push_back({std::move(frame), false});
                }
                return sc;
            };
        out.push_back(straight("straight_s100", 1.0F, 150, 200, 40, 8));
        out.push_back(straight("straight_s150", 1.5F, 150, 200, 40, 8));
        out.push_back(straight("long_trail", 1.0F, 40, 120, 60, 9));
        out.push_back(straight("edge_clip", 1.0F, 560, 380, 40, 8));
        {
            auto sc = straight("large_output", 1.0F, 900, 600, 40, 8);
            sc.width = 2560;
            sc.height = 1440;
            out.push_back(std::move(sc));
        }
        {
            Scenario sc;
            sc.name = "curved_micro";
            sc.compare_at = {6, 40};
            for (unsigned i = 0; i < 48; ++i) {
                std::vector<bs::Record> frame{trail(120,
                    240,
                    float(i) * 7,
                    40 * std::sin(float(i) * .12F),
                    10,
                    2,
                    4 + .05F * float(i),
                    i + 1 == 48)};
                if (i % 9 == 4)
                    frame.push_back(release(
                        120, 240, float(i) * 7, 40 * std::sin(float(i) * .12F), .1F * float(i)));
                sc.frames.push_back({std::move(frame), false});
            }
            out.push_back(std::move(sc));
        }
        return out;
    }

    // A host whose layers are real GLES framebuffers, blitted to an output image.
    struct Host final : s::ContinuationHost {
        a::ContinuationBroker broker;
        a::ScopedContinuation scope{{11, 0, {1, 1}}, {a::ScopeKind::Regular, 2}};
        a::ProducerKey producer{1, 11, 0, 1};
        a::ContinuationLimits limits;
        std::vector<a::RecordLane> lanes;
        Image output;
        unsigned width, height;
        double scale;
        std::map<std::uint64_t, std::unique_ptr<Image>> images;
        std::vector<std::unique_ptr<Image>>
            pool;  // layers are pooled as the compositor pools its work buffers
        std::uint64_t next = 1, layer_bytes = 0, layer_peak = 0, footprint_peak = 0;
        a::SubmissionWitness active{};
        unsigned layers_acquired = 0;
        a::Clock::time_point origin = a::Clock::now();

        Host(const s::ContinuationDeclaration &decl, unsigned w, unsigned h, double s)
            : limits(decl.limits),
              lanes(decl.lanes),
              output(unsigned(w * s), unsigned(h * s)),
              width(w),
              height(h),
              scale(s) {
            require(broker.reserve_producer(
                        producer, 0, a::PublicationKind::AcceptedOwnerDraw, limits, lanes),
                "reserve producer");
        }
        a::SubmissionWitness witness(std::uint64_t serial) const {
            a::SubmissionWitness w{};
            w.output = scope.key.output;
            w.serial = w.model_frame = serial;
            w.exclusion_epoch = 3;
            w.physical_output = 4;
            w.swapchain = 5;
            w.buffer = 6 + serial;
            w.renderbuffer = 7 + serial;
            w.regular_workspace = 2;
            w.scene_resources = 8;
            w.context = 9;
            w.backend = 10;
            w.egl_owner = 11;
            w.primary_pass = 12;
            w.main_fb = 13;
            w.main_color = 14;
            w.out_fb = 15;
            w.logical_width = width;
            w.logical_height = height;
            w.scale = scale;
            w.width = output.width;
            w.height = output.height;
            w.time = origin + std::chrono::nanoseconds(std::int64_t(double(serial) * 1e9 / 60.0));
            return w;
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
            std::uint16_t count,
            std::span<const std::byte> bytes,
            a::WindowId,
            float) noexcept override {
            return broker.stage_records(p, d, r, sample, count, bytes);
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
        bool publish_notice(const a::ProducerNotice &n) noexcept override {
            return broker.publish_notice(n);
        }
        bool seal_collection(const a::SubmissionWitness &w) noexcept override {
            return broker.seal_collection(w);
        }
        std::optional<a::ScreenTick> begin_output_tick(const a::ScopedContinuation &sc,
            const a::SubmissionWitness &w,
            a::Clock::time_point now,
            bool visible) noexcept override {
            return broker.begin_output_tick(sc, w, now, visible);
        }
        std::optional<std::uint64_t> resolve_producer_token(
            const a::ScopedContinuation &sc, a::ProducerKey p) const noexcept override {
            return sc == scope && p == producer ? std::optional<std::uint64_t>{PRODUCER_TOKEN}
                                                : std::nullopt;
        }
        std::optional<std::size_t> resolve_body_tokens(const a::SubmissionWitness &,
            a::WindowId,
            std::span<std::uint64_t>) const noexcept override {
            return std::nullopt;
        }
        std::optional<s::ContinuationOutputFacts> output_facts(const a::ScopedContinuation &sc,
            const a::SubmissionWitness &w) const noexcept override {
            if (sc != scope || w != active) return {};
            return s::ContinuationOutputFacts{
                {0, 0, double(width), double(height)}, scale, 1, 0, STREAM_SEED};
        }
        std::optional<a::ContinuationPacket> packet(
            const a::ScreenTick &t, std::size_t i) const noexcept override {
            return broker.packet(t, i);
        }
        std::optional<a::ProducerNotice> notice(
            const a::ScreenTick &t, std::size_t i) const noexcept override {
            return broker.notice(t, i);
        }
        bool with_packet_bytes(const a::ScreenTick &t,
            a::ContinuationPacketReader r,
            void *d) const noexcept override {
            return broker.with_packet_bytes(t, r, d);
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
        std::optional<a::CommittedScreen> replay(const a::ScopedContinuation &sc,
            const a::SubmissionWitness &w) const noexcept override {
            return broker.replay(sc, w);
        }
        void retire_scope(const a::ScopedContinuation &sc) noexcept override {
            broker.retire_scope(sc);
        }
        bool with_post_wallpaper(const a::SubmissionWitness &,
            const s::PostWallpaperRequest &,
            s::PostWallpaperRender,
            void *) noexcept override {
            return false;
        }
        bool queue(const a::SubmissionWitness &w,
            s::ContinuationPlanStage stage,
            std::uint64_t token) noexcept override {
            return w == active && stage == s::ContinuationPlanStage::PostWindows && token == 42;
        }
        std::optional<s::ContinuationLayer> acquire_layer(const a::SubmissionWitness &w,
            const a::ScopedContinuation &sc,
            a::ScreenRevision revision,
            std::uint64_t placement,
            std::uint32_t lw,
            std::uint32_t lh,
            const s::ContinuationGeometry &geometry) noexcept override {
            if (w != active || sc != scope) return {};
            const auto id = next++;
            try {
                const auto free = std::find_if(pool.begin(), pool.end(), [&](const auto &item) {
                    return item->width == lw && item->height == lh;
                });
                if (free != pool.end()) {
                    images.emplace(id, std::move(*free));
                    pool.erase(free);
                } else
                    images.emplace(id, std::make_unique<Image>(lw, lh));
            } catch (...) {
                return {};
            }
            layer_bytes += std::uint64_t{lw} * lh * 4;
            ++layers_acquired;
            layer_peak = std::max(layer_peak, std::uint64_t{lw} * lh * 4);
            if (placement)
                footprint_peak = std::max(footprint_peak,
                    std::uint64_t{lw} * lh * 4);  // placement 0 is the update scratch
            return s::ContinuationLayer{id,
                sc.key.prepared_generation,
                w.context,
                lw,
                lh,
                revision,
                placement,
                geometry,
                s::ContinuationLayerState::Candidate};
        }
        bool with_layer_target(const a::SubmissionWitness &w,
            const s::ContinuationLayer &layer,
            s::ContinuationRender render,
            void *context) noexcept override {
            const auto it = images.find(layer.lease);
            if (w != active || it == images.end()) return false;
            return render(
                context, {it->second->framebuffer, it->second->texture, layer.width, layer.height});
        }
        bool promote_layer(
            const a::SubmissionWitness &w, const s::ContinuationLayer &layer) noexcept override {
            return w == active && images.contains(layer.lease);
        }
        void release_layer(const s::ContinuationLayer &layer) noexcept override {
            const auto it = images.find(layer.lease);
            if (it == images.end()) return;
            try {
                pool.push_back(std::move(it->second));
            } catch (...) {
            }
            images.erase(it);
        }
        bool begin_paint(const a::SubmissionWitness &w,
            std::uint64_t token,
            const s::ContinuationLayer &layer) noexcept override {
            const auto it = images.find(layer.lease);
            if (w != active || token != 42 || it == images.end()) return false;
            if (layer.state == s::ContinuationLayerState::Candidate &&
                !broker.note_screen_paint(scope, layer.revision, w))
                return false;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, it->second->framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, output.framebuffer);
            const auto &c = layer.geometry.clip;
            // The layer is an upright GL image whose top edge is the clip's top edge; the clip is a
            // y-down output rectangle, so both are flipped into GL rows.
            const int top = int(output.height) - c.y;
            glBlitFramebuffer(0,
                int(layer.height) - int(c.height),
                int(c.width),
                int(layer.height),
                c.x,
                top - int(c.height),
                c.x + int(c.width),
                top,
                GL_COLOR_BUFFER_BIT,
                GL_NEAREST);
            return glGetError() == GL_NO_ERROR;
        }
        bool accept_body(const a::SubmissionWitness &, a::WindowId) noexcept override {
            return false;
        }
    };

    void write_ppm(const std::filesystem::path &path,
        unsigned w,
        unsigned h,
        const std::vector<unsigned char> &rgba) {
        std::ofstream f(path, std::ios::binary);
        f << "P6\n" << w << ' ' << h << "\n255\n";
        // Rows are stored bottom-up in GL; write top-down.
        for (unsigned y = 0; y < h; ++y) {
            const unsigned row = h - 1 - y;
            for (unsigned x = 0; x < w; ++x)
                f.write(reinterpret_cast<const char *>(&rgba[(std::size_t{row} * w + x) * 4]), 3);
        }
    }

    double percentile(std::vector<double> v, double q) {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, std::size_t(q * double(v.size())))];
    }

    struct CheckpointResult {
        unsigned after_last = 0;
        bool golden_ok = false;
        bool bounds_ok = false;
        std::size_t covered_package = 0;
        std::size_t escaped_pixels = 0;
    };

    struct Result {
        std::string name;
        std::vector<CheckpointResult> checkpoints;
        std::vector<double> package_ms;
        std::vector<double> package_cpu_ms, begin_ms, draw_ms;
        std::uint64_t oracle_footprint_peak = 0, package_bytes = 0, package_draws = 0,
                      package_peak = 0, package_footprint_peak = 0;
        bool ok = true;
        unsigned dropped = 0;
    };

    using Clock = std::chrono::steady_clock;
    double ms(Clock::duration d) {
        return std::chrono::duration<double, std::milli>(d).count();
    }

    Result run(const s::Package &package_template,
        const Scenario &sc,
        const std::filesystem::path &golden_dir,
        const golden_image::Tolerance &tolerance,
        bool update_golden,
        const std::filesystem::path &capture,
        bool report_only) {
        Result result;
        result.name = sc.name;
        auto package = package_template;
        require(package.continuations.size() == 1, "Bubble continuation missing");
        const auto decl = package.continuations[0];
        auto values = s::parameter_values(package);
        require(bool(values), "parameter values");
        s::Program program;
        std::string error;
        require(program.initialize_window(std::move(package), *values, error, eglGetProcAddress),
            "program: " + error);

        Host host(decl, sc.width, sc.height, sc.scale);
        s::ContinuationConsumer consumer(host, host.scope);
        // CPU BubbleWake oracle mirrors the same one-frame-latency timeline to verify bounds and
        // footprint containment without requiring the retired native GL renderer.
        BubbleWake wake((STREAM_SEED ^ PRODUCER_TOKEN) * 0x9E3779B97F4A7C15ULL);
        std::vector<bs::Record> pending, delivering;
        bool first_tick_done = false, scope_reserved = false, detached = false, completed = false;
        std::uint64_t revision = 0;
        const auto total = unsigned(sc.frames.size()) + sc.tail;
        const double pw = host.output.width, ph = host.output.height;
        for (unsigned n = 1; n <= total; ++n) {
            const auto w = host.witness(n);
            host.active = w;
            require(host.broker.acquire_submission(w, {true, false, true}), "acquire submission");
            if (!scope_reserved) {
                require(host.broker.reserve_scope(host.scope, host.limits), "reserve scope");
                scope_reserved = true;
            }
            const bool tick = host.broker.scope_needs_tick(host.scope, w);
            host.output.clear();
            glFinish();

            // ---- package frame ----
            const auto p0 = Clock::now();
            bool began = false;
            double begin_time = 0, draw_time = 0;
            if (tick) {
                const auto b0 = Clock::now();
                require(consumer.begin(program, w, true, error), "consumer begin: " + error);
                begin_time = ms(Clock::now() - b0);
                began = true;
                if (consumer.has_candidate_placement(s::ContinuationPlacement::UnderOwner))
                    require(
                        consumer.skip(w, s::ContinuationPlacement::UnderOwner), "skip under-owner");
                if (consumer.has_candidate_placement(s::ContinuationPlacement::PostWindows)) {
                    const auto d0 = Clock::now();
                    require(consumer.plan(s::ContinuationConsumer::Paint::Candidate,
                                w,
                                s::ContinuationPlacement::PostWindows,
                                42),
                        "plan");
                    require(consumer.draw(s::ContinuationConsumer::Paint::Candidate,
                                w,
                                s::ContinuationPlacement::PostWindows,
                                42),
                        "draw");
                    draw_time = ms(Clock::now() - d0);
                }
            }
            const unsigned idx = n - 1;
            if (idx < sc.frames.size() && !sc.frames[idx].records.empty()) {
                const auto &records = sc.frames[idx].records;
                auto s1 = host.broker.stage_records(host.producer,
                    0,
                    {++revision},
                    {w.model_frame, 0},
                    std::uint16_t(records.size()),
                    std::as_bytes(std::span(records)));
                require(s1.has_value(), "stage records");
                const bool accepted = host.broker.accept_owner(
                    {*s1, w, host.scope.scope, a::OwnerDrawProof::FinalMappedBody, .5F, 9, true});
                if (!accepted) {
                    require(host.broker.discard_staged(*s1), "discard staged");
                    ++result.dropped;
                } else {
                    if (!detached) {
                        require(host.broker.publish_notice({host.producer,
                                    0,
                                    {revision},
                                    a::ProducerNoticeKind::OwnerDetached,
                                    .5F,
                                    9,
                                    {}}),
                            "detach notice");
                        detached = true;
                    }
                    if (sc.frames[idx].last || idx + 1 == sc.frames.size()) {
                        require(host.broker.publish_notice({host.producer,
                                    0,
                                    {revision},
                                    a::ProducerNoticeKind::Completed,
                                    .5F,
                                    9,
                                    {}}),
                            "completed notice");
                        completed = true;
                    }
                }
                if (accepted || !g_mirror_drops)
                    pending.insert(pending.end(), records.begin(), records.end());
            }
            require(host.broker.seal_collection(w), "seal");
            require(host.broker.composed({w, w.serial + 100, {}}), "composed");
            if (began) require(consumer.composed({w, w.serial + 100, {}}), "consumer composed");
            require(host.broker.commit_result({w, w.serial + 100, true}), "commit");
            if (began) {
                const a::CommitReceipt receipt{w, w.serial + 100, true};
                const auto committed = host.broker.committed_revision(host.scope, receipt);
                require(consumer.result(receipt, committed), "consumer result");
            }
            if (g_verbose)
                std::printf("  [%s] frame %u tick=%d began=%d draws=%llu layers=%zu pending=%zu\n",
                    sc.name.c_str(),
                    n,
                    int(tick),
                    int(began),
                    (unsigned long long)consumer.statistics().draws,
                    host.images.size(),
                    delivering.size());
            const auto p1 = Clock::now();
            glFinish();
            const auto p2 = Clock::now();
            if (consumer.retired()) {
                if (!report_only) require(false, "consumer retired early");
                result.ok = false;
                break;
            }

            // ---- CPU wake oracle bounds tracking ----
            if (tick) {
                wake.advance(first_tick_done ? double(TICK) : 0.0);
                first_tick_done = true;
                for (const auto &r : delivering) {
                    if (r.kind == unsigned(bs::Kind::Trail)) {
                        const hyprimate::BubbleTrailPoint p{
                            .position = {r.position[0], r.position[1]},
                            .velocity = {r.velocity[0], r.velocity[1]},
                            .half_width = r.width,
                            .thickness = r.thickness,
                            .strand = r.strand,
                            .provisional = bool(r.flags & bs::Provisional),
                            .last = bool(r.flags & bs::Last)};
                        wake.extend(p, {r.origin[0], r.origin[1]});
                    } else if (r.kind == unsigned(bs::Kind::Release)) {
                        hyprimate::BubbleRelease q{};
                        q.micro.centre = {r.position[0], r.position[1]};
                        q.micro.anchor = {r.anchor[0], r.anchor[1]};
                        q.micro.radius = r.radius;
                        q.micro.growth = 1;
                        q.micro.thickness = r.thickness;
                        q.micro.seed = r.seed;
                        q.micro.flow = r.flow;
                        q.micro.attach = r.attach;
                        q.micro.visibility = 1;
                        q.micro.squash = {r.squash[0], r.squash[1]};
                        q.velocity = {r.velocity[0], r.velocity[1]};
                        q.squash_rate = {r.squash_rate[0], r.squash_rate[1]};
                        q.life = r.life;
                        wake.release(q, {r.origin[0], r.origin[1]});
                    }
                }
            }
            delivering = std::move(pending);
            pending.clear();
            const auto bounds = wake.bounds();
            int clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;
            if (bounds.w > 0 && bounds.h > 0 && std::isfinite(bounds.w) &&
                std::isfinite(bounds.h)) {
                const double sx = bounds.x * sc.scale, sy = bounds.y * sc.scale;
                const double sw = bounds.w * sc.scale, sh = bounds.h * sc.scale;
                clip_x0 = std::max(0, int(std::floor(sx)));
                clip_y0 = std::max(0, int(std::floor(sy)));
                clip_x1 = std::min(int(pw), int(std::ceil(sx + sw)));
                clip_y1 = std::min(int(ph), int(std::ceil(sy + sh)));
                if (clip_x1 > clip_x0 && clip_y1 > clip_y0) {
                    const auto cw = static_cast<std::uint64_t>(clip_x1 - clip_x0);
                    const auto ch = static_cast<std::uint64_t>(clip_y1 - clip_y0);
                    result.oracle_footprint_peak =
                        std::max<std::uint64_t>(result.oracle_footprint_peak, cw * ch * 4);
                }
            }

            const unsigned afterLast = n > sc.frames.size() ? n - unsigned(sc.frames.size()) : 0;
            if (tick && n >= 8) {
                result.package_ms.push_back(ms(p2 - p0));
                result.package_cpu_ms.push_back(ms(p1 - p0));
                result.begin_ms.push_back(begin_time);
                result.draw_ms.push_back(draw_time);
            }
            if (std::find(sc.compare_at.begin(), sc.compare_at.end(), afterLast) !=
                    sc.compare_at.end() &&
                tick) {
                const auto pkg_pixels = host.output.pixels();
                const auto stem = "wake-" + sc.name + "-f" + std::to_string(afterLast);
                CheckpointResult cp{};
                cp.after_last = afterLast;
                cp.golden_ok = golden_image::verify_or_update(golden_dir / (stem + ".png"),
                    host.output.width,
                    host.output.height,
                    pkg_pixels.data(),
                    tolerance,
                    update_golden,
                    stem.c_str());
                // Verify rendered pixels stay inside the CPU BubbleWake scaled bounds (y-down).
                for (unsigned gl_y = 0; gl_y < host.output.height; ++gl_y) {
                    const int out_y = int(host.output.height) - 1 - int(gl_y);
                    for (unsigned x = 0; x < host.output.width; ++x) {
                        const auto alpha =
                            pkg_pixels[(std::size_t{gl_y} * host.output.width + x) * 4 + 3];
                        if (alpha == 0) continue;
                        ++cp.covered_package;
                        if (int(x) < clip_x0 - 2 || int(x) > clip_x1 + 2 || out_y < clip_y0 - 2 ||
                            out_y > clip_y1 + 2)
                            ++cp.escaped_pixels;
                    }
                }
                cp.bounds_ok = cp.covered_package > 0 && cp.escaped_pixels == 0;
                result.checkpoints.push_back(cp);
                if (!capture.empty()) {
                    write_ppm(capture / (stem + "_package.ppm"),
                        host.output.width,
                        host.output.height,
                        pkg_pixels);
                }
            }
        }
        (void)completed;
        result.package_bytes = host.layer_bytes;
        result.package_draws = host.layers_acquired;
        result.package_peak = host.layer_peak;
        result.package_footprint_peak = host.footprint_peak;
        consumer.retire();
        return result;
    }
}  // namespace

int main(int argc, char *const *argv) try {
    std::string package_path, capture_dir;
    bool report_only = false, es30 = false, nvidia = false, skip_timing = false,
         update_golden = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--report-only")
            report_only = true;
        else if (arg == "--verbose")
            g_verbose = true;
        else if (arg == "--skip-timing")
            skip_timing = true;
        else if (arg == "--mirror-drops")
            g_mirror_drops = true;
        else if (arg == "--require-es30")
            es30 = true;
        else if (arg == "--require-nvidia")
            nvidia = true;
        else if (arg == "--update-golden")
            update_golden = true;
        else if (arg == "--capture-dir" && i + 1 < argc)
            capture_dir = argv[++i];
        else if (package_path.empty())
            package_path = std::string(arg);
        else
            return 2;
    }
    if (package_path.empty()) return 2;
    const gl_harness::CContext context(1920, 1080);
    require(context.valid(), "EGL unavailable");
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    std::printf(
        "GL_VERSION=%s GL_RENDERER=%s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    require(!es30 || (major == 3 && minor == 0), "actual GLES 3.0 required");
    if (nvidia) {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        require(renderer && std::string_view(renderer).find("NVIDIA") != std::string_view::npos,
            "NVIDIA required");
    }
    if (!capture_dir.empty()) std::filesystem::create_directories(capture_dir);
    auto package = s::load_package(package_path);
    require(bool(package), package ? "" : package.error());
    const std::filesystem::path golden_dir(HYPRIMATE_GOLDEN_DIR);
    const auto tolerance = golden_tolerance(is_llvmpipe());
    bool failed = false;
    std::string json = "{\"renderer\":\"" +
                       std::string(reinterpret_cast<const char *>(glGetString(GL_RENDERER))) +
                       "\",\"scenarios\":[";
    bool first = true;
    for (const auto &sc : scenarios()) {
        auto result =
            run(*package, sc, golden_dir, tolerance, update_golden, capture_dir, report_only);
        const auto pkg50 = percentile(result.package_ms, .5),
                   pkg95 = percentile(result.package_ms, .95);
        std::printf("%-14s frames=%zu dropped_samples=%u\n",
            sc.name.c_str(),
            result.package_ms.size(),
            result.dropped);
        bool visual_ok = !result.checkpoints.empty() && result.ok &&
                         result.checkpoints.size() == sc.compare_at.size();
        for (const auto &cp : result.checkpoints) {
            std::printf("  checkpoint[f%u] golden=%s bounds=%s coverage=%zu escaped=%zu\n",
                cp.after_last,
                cp.golden_ok ? "PASS" : "FAIL",
                cp.bounds_ok ? "PASS" : "FAIL",
                cp.covered_package,
                cp.escaped_pixels);
            visual_ok = visual_ok && cp.golden_ok && cp.bounds_ok;
        }
        // Verify tight footprint allocation: package draw-layer peak stays well below full output
        // on large outputs and close to the CPU BubbleWake footprint peak.
        const auto full_output_bytes =
            std::uint64_t(unsigned(sc.width * sc.scale)) * unsigned(sc.height * sc.scale) * 4;
        const bool footprint_ok =
            result.package_draws > 0 && result.package_footprint_peak > 0 &&
            result.package_footprint_peak <=
                std::max<std::uint64_t>(result.oracle_footprint_peak * 2 + 65536, 262144) &&
            (sc.width < 2000 || result.package_footprint_peak < full_output_bytes / 4);
        std::printf("  package ms p50=%.3f p95=%.3f p99=%.3f (cpu p50=%.3f)\n",
            pkg50,
            pkg95,
            percentile(result.package_ms, .99),
            percentile(result.package_cpu_ms, .5));
        std::printf(
            "  package phases p50: begin(guest update)=%.3f draw(raster+paint)=%.3f "
            "other(broker)=%.3f ms\n",
            percentile(result.begin_ms, .5),
            percentile(result.draw_ms, .5),
            std::max(0.0,
                percentile(result.package_cpu_ms, .5) - percentile(result.begin_ms, .5) -
                    percentile(result.draw_ms, .5)));
        std::printf(
            "  layer bytes: oracle footprint=%llu package draw-layer peak=%llu (any layer incl. "
            "update scratch peak=%llu, %llu layers)\n",
            (unsigned long long)result.oracle_footprint_peak,
            (unsigned long long)result.package_footprint_peak,
            (unsigned long long)result.package_peak,
            (unsigned long long)result.package_draws);
        std::printf("  visual=%s footprint=%s timing=%s\n",
            visual_ok ? "PASS" : "FAIL",
            footprint_ok ? "PASS" : "FAIL",
            skip_timing ? "SKIPPED" : "RECORDED");
        failed = failed || !visual_ok || !footprint_ok;
        json += std::string(first ? "" : ",") + "{\"name\":\"" + sc.name +
                "\",\"package_p50\":" + std::to_string(pkg50) +
                ",\"package_p95\":" + std::to_string(pkg95) +
                ",\"visual_ok\":" + (visual_ok ? "true" : "false") + "}";
        first = false;
    }
    json += "]}\n";
    if (!capture_dir.empty())
        std::ofstream(std::filesystem::path(capture_dir) / "observations.json") << json;
    if (failed && !report_only) {
        std::fputs("Bubble wake golden/bounds verification failed\n", stderr);
        return 1;
    }
    std::puts("Bubble wake golden verification done");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}

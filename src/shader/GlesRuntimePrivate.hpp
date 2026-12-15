#pragma once

#include <algorithm>
#include <ranges>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "GlesWorkerAdvance.hpp"
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#include <cstdlib>
#include <ctime>
#endif

#include "../compute/Compute.hpp"
#include "../wasm/WasmRuntime.hpp"
#include "../wasm/WindowWorker.hpp"
#include "GlesRenderExecution.hpp"
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
#include "GlesSmokeDiagnostics.hpp"
#endif
#include "GlesState.hpp"
#include "PresentationTracker.hpp"
#include "gl/EglContext.hpp"

#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
#include "compute/tests/NestedCpuAdapter.hpp"
#endif

namespace hyprimate::shader::gles_detail {
    inline constexpr unsigned MAX_EXTENT = 8192;
    inline constexpr std::uint64_t MAX_PIXELS = 16'777'216;
    inline constexpr std::array<GLfloat, 4> TRANSPARENT{};
    inline constexpr Statistics EMPTY_STATS{};
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    inline bool smoke_live_timing_enabled() noexcept {
        static const bool enabled = [] {
            const auto *value = std::getenv("HYPRIMATE_SMOKE_PRIVATE_DIAGNOSTICS");
            return value && std::string_view{value} == "timing";
        }();
        return enabled;
    }
    inline double smoke_thread_cpu_ms() noexcept {
        timespec value{};
        return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) == 0
                   ? double(value.tv_sec) * 1000.0 + double(value.tv_nsec) / 1'000'000.0
                   : 0;
    }
    struct SmokeHostTimer {
        double *wall, *cpu;
        std::chrono::steady_clock::time_point start{};
        double cpu_start = 0;
        SmokeHostTimer(double *w, double *c) : wall(w), cpu(c) {
            if (wall) {
                start = std::chrono::steady_clock::now();
                cpu_start = smoke_thread_cpu_ms();
            }
        }
        ~SmokeHostTimer() {
            if (wall) {
                *wall += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                             .count();
                *cpu += smoke_thread_cpu_ms() - cpu_start;
            }
        }
    };
#endif

    struct PixelFormat {
        GLenum internal, layout, type;
        unsigned bytes;
    };

    constexpr PixelFormat pixel_format(Format format) {
        switch (format) {
            case Format::R8:
                return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1};
            case Format::RG8:
                return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2};
            case Format::RGBA8:
                return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
            case Format::R16F:
                return {GL_R16F, GL_RED, GL_HALF_FLOAT, 2};
            case Format::RG16F:
                return {GL_RG16F, GL_RG, GL_HALF_FLOAT, 4};
            case Format::RGBA16F:
                return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8};
            case Format::R32F:
                return {GL_R32F, GL_RED, GL_FLOAT, 4};
            case Format::RG32F:
                return {GL_RG32F, GL_RG, GL_FLOAT, 8};
            case Format::RGBA32F:
                return {GL_RGBA32F, GL_RGBA, GL_FLOAT, 16};
        }
        return {};
    }

    struct Extent {
        unsigned width = 0, height = 0;
        bool operator==(const Extent &) const = default;

        bool bounded() const {
            return width != 0 && height != 0 && width <= MAX_EXTENT && height <= MAX_EXTENT &&
                   std::uint64_t{width} * height <= MAX_PIXELS;
        }
    };

    inline Extent texture_extent(const Size &size, Extent capture) {
        if (size.width != 0) {
            return {size.width, size.height};
        }
        return {
            std::max(1U, static_cast<unsigned>(std::ceil(capture.width * double{size.scale[0]}))) +
                size.padding[0],
            std::max(1U, static_cast<unsigned>(std::ceil(capture.height * double{size.scale[1]}))) +
                size.padding[1]};
    }

    inline void texture_storage(GLuint &name, const Texture &texture, Extent extent) {
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(
            GL_TEXTURE_2D, 1, pixel_format(texture.format).internal, extent.width, extent.height);
        const GLint filter = texture.linear ? GL_LINEAR : GL_NEAREST;
        const GLint wrap = texture.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    }

    inline constexpr GLenum draw_primitive(Primitive primitive) {
        switch (primitive) {
            case Primitive::Points:
                return GL_POINTS;
            case Primitive::Lines:
                return GL_LINES;
            case Primitive::Triangles:
                return GL_TRIANGLES;
            case Primitive::TriangleStrip:
                return GL_TRIANGLE_STRIP;
        }
        return GL_TRIANGLES;
    }

    inline bool linear_host_image(ResourceKind kind) noexcept {
        return kind == ResourceKind::Source || kind == ResourceKind::Destination ||
               kind == ResourceKind::Original || kind == ResourceKind::Processed ||
               kind == ResourceKind::WorkspaceView || kind == ResourceKind::WorkspaceItem ||
               kind == ResourceKind::LowerScene;
    }

    inline GLuint environmental_texture(
        ResourceKind kind, const EnvironmentInputs &inputs) noexcept {
        switch (kind) {
            case ResourceKind::Original:
                return inputs.original;
            case ResourceKind::Processed:
                return inputs.processed;
            case ResourceKind::EnvironmentState:
                return inputs.state;
            case ResourceKind::Disturbances:
                return inputs.disturbances;
            default:
                return 0;
        }
    }

    inline const Mesh *pass_mesh(const Package &package, const Pass &pass) {
        return pass.mesh < 0 ? nullptr : &package.meshes[static_cast<unsigned>(pass.mesh)];
    }

    // Highest vertex referenced by a draw, exclusive. Indexed meshes use the
    // actual indices in the drawn range; an index stream's values are not
    // host-readable, so its declared vertex count is the safe bound.
    inline std::uint64_t mesh_vertex_requirement(
        const Mesh &mesh, std::uint64_t first, std::uint64_t count) noexcept {
        if (!count) return 0;
        if (mesh.index_stream) return mesh.count;
        if (!mesh.indices.empty()) {
            std::uint64_t highest = 0;
            const auto end = std::min<std::uint64_t>(first + count, mesh.indices.size());
            for (std::uint64_t i = first; i < end; ++i)
                highest = std::max<std::uint64_t>(
                    highest, std::uint64_t{mesh.indices[static_cast<std::size_t>(i)]} + 1);
            return highest;
        }
        return first + count;
    }

    // Bytes an attribute reads through its last drawn vertex, saturating on
    // overflow. A zero stride is tightly packed, as in GL.
    inline std::uint64_t vertex_attribute_bytes(
        const Attribute &attribute, std::uint64_t vertices) noexcept {
        if (!vertices) return 0;
        constexpr std::uint64_t limit = ~std::uint64_t{0};
        const std::uint64_t component_bytes = std::uint64_t{attribute.components} * sizeof(GLfloat);
        const std::uint64_t stride =
            attribute.stride ? attribute.stride : std::max<std::uint64_t>(component_bytes, 1);
        const std::uint64_t rows = vertices - 1;
        std::uint64_t required = attribute.offset;
        const std::uint64_t span =
            stride && rows > (limit - required) / stride ? limit : rows * stride;
        required = span > limit - required ? limit : required + span;
        return component_bytes > limit - required ? limit : required + component_bytes;
    }

    enum Uniform : std::size_t {
        Progress,
        Elapsed,
        Delta,
        Duration,
        Scale,
        SizeXY,
        TargetSize,
        Pointer,
        Seed,
        SourceUV,
        Domain,
        PhysicalOrigin,
        PhysicalSource,
        EventID,
        PointerValid,
        Fullscreen,
        Iteration,
        Iterations,
        DestinationUV,
        Geometry,
        PreviousGeometry,
        Velocity,
        Direction,
        Held,
        Settling,
        BlurMask,
        OutputSize,
        OutputOrigin,
        OutputRect,
        OriginalUV,
        OriginalAvailable,
        ProcessedAvailable,
        StateAvailable,
        DisturbancesAvailable,
        InteractionCount,
        WorkspaceLiveMix,
        WorkspaceSameWallpaper,
        SnapshotBacking,
        SnapshotCropOrigin,
        SnapshotRect,
        WindowBody,
        WindowGoalBody,
        WindowCursor,
        WindowCursorValid,
        DragVelocity,
        DragVelocityValid,
        LowerSceneAvailable,
        LowerSceneUV,
        WindowRounding,
        WindowRadii,
        WindowRoundingPower,
        SceneProjection,
        SceneInverse,
        SceneFrom,
        SceneTo,
        SceneCamera,
        SceneOrigin,
        SceneOptions,
        ItemTransform,
        ItemGeometry,
        ItemMaterial,
        ItemTint,
        UniformCount
    };

    // Reflected lifecycle input bits are ordered with their uniform locations.
    constexpr unsigned window_input_bit(Uniform uniform) noexcept {
        return 1U << (uniform - WindowBody);
    }

    struct Block {
        Ref buffer;
        GLsizeiptr bytes;
    };

    inline void set_value(GLint location, const Value &value) {
        switch (value.type) {
            case ValueType::Float:
                glUniform1f(location, value.numbers[0]);
                break;
            case ValueType::Int:
            case ValueType::Bool:
                glUniform1i(location, value.integer);
                break;
            case ValueType::Vec2:
                glUniform2fv(location, 1, value.numbers.data());
                break;
            case ValueType::Vec3:
                glUniform3fv(location, 1, value.numbers.data());
                break;
            case ValueType::Vec4:
                glUniform4fv(location, 1, value.numbers.data());
                break;
        }
    }

    struct CompiledKernel {
        compute::Kernel kernel;
        std::size_t batch_offset;
    };

    struct CompiledPass {
        GLuint program = 0;
        std::array<GLint, UniformCount> uniforms;
        std::array<Ref, MAX_SHADER_SAMPLERS> samplers{};
        std::unique_ptr<std::array<GLint, MAX_SHADER_SAMPLERS>> field_sizes;
        std::unique_ptr<CompiledKernel> kernel;
        std::vector<std::pair<GLint, unsigned>> cpu_parameters;
        unsigned cpu_function = 0;
        GLint interactions = -1;
        GLint interaction_vectors = 0;
        bool uses_environment = false;
        // True when this pass reuses an earlier clone's linked program;
        // reflection then validates without rewriting program-object state.
        bool linked_shared = false;
        std::array<Block, MAX_BLOCK_BINDINGS> blocks{};
        unsigned sampler_count = 0, block_count = 0;
        std::uint32_t active_attributes = 0;
        std::uint32_t volume_units = 0;

        CompiledPass() {
            uniforms.fill(-1);
        }
    };

    struct TexturePair {
        Extent size;
        std::array<GLuint, 2> names{};
        unsigned read = 0;

        GLuint name(Side side) const {
            return names[read ^ static_cast<unsigned>(side == Side::Write)];
        }
    };

    struct BufferPair {
        std::array<GLuint, 2> names{};
        unsigned read = 0;
    };

    struct DepthAttachment {
        GLuint name = 0;
        Extent size;
        std::string_view group;
        bool named = false;
        bool output_only = false;
    };

    struct DrawFramebuffer {
        GLuint name = 0;
        Extent size;
        std::array<GLuint, MAX_TEXTURES> attached{};
        unsigned depth_index = MAX_PASSES;
    };

    struct VertexArray {
        GLuint name = 0;
        std::array<GLuint, 16> attached{};
        GLuint index_stream = 0;
        unsigned index_count = 0;
    };

    inline std::array<float, 4> seed_values(std::uint64_t seed) {
        std::array<float, 4> values{};
        for (auto &value : values) {
            // SplitMix64. A high 24-bit integer converts to float without rounding to 1.
            auto x = (seed += 0x9e3779b97f4a7c15ULL);
            x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
            x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
            x ^= x >> 31;
            value = static_cast<float>(x >> 40) * (1.F / 16777216.F);
        }
        return values;
    }

    struct Timing {
        Frame frame;
        std::array<float, 4> seed = seed_values(0);
        const Values *raster_values = nullptr;
        const std::array<unsigned, MAX_MESHES> *staged_index_counts = nullptr;
    };
    struct FieldPairStorage {
        compute::FieldDesc descriptor;
        std::array<compute::Field, 2> sides;
        unsigned read = 0;
    };

}  // namespace hyprimate::shader::gles_detail

namespace hyprimate::shader {
    struct Program::Impl {
        const Package package;
        Values values;
        gles_detail::Limits limits;
        gles_detail::IndexedColor color;
        Statistics stats;
        std::array<gles_detail::CompiledPass, MAX_PASSES> passes;
        // Distinct GL program names created by prepare(), in creation order.
        // Cloned passes may share one name; teardown deletes each name once.
        std::vector<GLuint> owned_programs;
        std::array<GLuint, MAX_TEXTURES> assets{};
        std::uint64_t immutable_asset_bytes = 0;
        std::array<GLuint, MAX_MESHES> elements{};
        std::array<std::uint32_t, MAX_MESHES> max_indices{};
        std::array<std::vector<std::uint32_t>, MAX_MESHES> prefix_max_indices;
        std::shared_ptr<void> compute_owner;
        std::unique_ptr<compute::Device> compute_device;
        gl::EglContextId owner_context;
        bool non_egl_owner_proved = false;
        compute::GlResolver owner_resolver;
        std::vector<std::reference_wrapper<const compute::Kernel>> compute_kernels;
        bool compute_only_simulation = false;
        std::shared_ptr<wasm::Module> cpu_module;
        std::optional<unsigned> capture_export_index;
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        std::optional<compute::fixture::Workload> benchmark_workload;
#endif
        GLuint source_sampler = 0, workspace_mip_sampler = 0;
        unsigned sampler_count = 0, block_count = 0, max_outputs = 1;
        std::uint32_t volume_units = 0;
        unsigned workspace_view_mask = 0;
        std::uint8_t window_input_demand = 0;
        bool has_feedback = false, samples_borrowed_target = false, blends_final = false,
             has_custom_blend = false, armed = true;
        bool requires_physical_placement = false;
        unsigned final_draws = 0;
        bool final_is_last = false, uses_frag_coord = false, uses_destination = false;
        bool final_source_over = true, requires_final_alpha = false;
        bool final_depth = false;
        bool source_free = false;

        bool direct() const noexcept;
        bool owner_context_is_current() const noexcept;
        void abandon_owner_resources() noexcept;
        explicit Impl(Package spec, const Values &resolved_values, std::shared_ptr<void> owner);
        ~Impl();
        bool prepare(const Values &values,
            GlResolver resolver,
            compute::GlResolver compute_resolver,
            compute::Backend backend,
            std::string &error);
        bool preflight_formats(std::string &error);
        bool upload(std::string &error);
    };

    HyprimateParameterV1 encode_window_parameter(const Value &value);
    bool decode_window_parameter(
        const HyprimateParameterV1 &wire, const Parameter &parameter, Value &value);
    struct WorkerWindowState {
        struct Receipt {
            std::uint64_t serial = 0;
            Frame frame{};
        };
        struct OpenPreparation {
            HyprimateWindowObservationV1 observation;
            Frame frame;
            double advance_s;
        };
        struct MotionAdvance {
            HyprimateWindowObservationV1 observation;
            Frame frame;
            double advance_s;
            bool held_edge;
        };
        struct MotionBacklog {
            std::array<MotionAdvance, 3> records;
            std::size_t head = 0, count = 0;
            std::uint32_t held = 0;  // Last source-authorized observation, not last offer.

            MotionAdvance &at(std::size_t offset) noexcept {
                return records[(head + offset) % records.size()];
            }
            void pop() noexcept {
                head = (head + 1) % records.size();
                --count;
            }
            void clear() noexcept {
                head = count = held = 0;
            }
        };
        // 32 queued jobs, four outputs, a running job and a held consumer pin.
        std::array<Receipt, 64> receipts{};
        wasm::WindowWorkerPool::Lease lease;
        wasm::WindowWorkerPool::Pin pin;
        struct DrawnRaster {
            wasm::WindowWorkerPool::Pin pin;
            WindowPose pose{};
            Values values;
            std::array<unsigned, MAX_MESHES> index_counts{};
        } candidate, checkpoint;
        bool restore_checkpoint = false;
        HyprimateWindowObservationV1 pending{};
        Frame frame{};
        std::uint64_t serial = 0, committed_serial = 0, accepted_serial = 0, seen_serial = 0,
                      authorized_tick = 0;
        std::optional<OpenPreparation> open_preparation;
        MotionBacklog motion_backlog;
        gles_detail::WorkerAdvanceBacklog open_backlog;
        std::chrono::steady_clock::time_point progress{};
        bool overload_reported = false;
        bool pending_authorization = false, completed = false, open_ready = false,
             closing_requested = false;
        PresentationTracker presentation;
    };
    static_assert(sizeof(WorkerWindowState) <= wasm::WindowWorkerAdapterBytes,
        "worker adapter exceeds its reserved staging envelope");
    namespace gles_detail {
        inline constexpr std::size_t window_worker_staging_bytes() noexcept {
            return wasm::WindowWorkerStagingBytes;
        }
    }  // namespace gles_detail
    struct WindowState {
        struct Range {
            std::uint32_t offset = 0, bytes = 0;
        };
        Values bank, staged_values, committed_values;
        std::array<Range, MAX_BUFFERS> ranges{};
        std::array<unsigned, MAX_MESHES> staged_index_counts{};
        WindowPose staged, committed;
        std::array<double, 2> staged_capture_pixels{};
        HyprimateWindowObservationV1 observation{};
        std::optional<HyprimateWindowObservationV1> capture_model_observation;
        Values capture_model_values;
        HyprimateWindowWorkerObstaclesV3 obstacles{};
        struct HandoffReceipt {
            WindowHandoff handoff;
        };
        std::array<HandoffReceipt, 3> handoff_receipts{};
        std::size_t next_handoff_receipt = 0;
        WindowHandoff staged_handoff, committed_handoff, scene_handoff, incoming_handoff;
        HyprimateWindowStepResultV1 step{};
        const HyprimateWindowOutputLayoutV1 *output_layout = nullptr;
        bool output_layout_valid = false;
        ContinuationIngress *continuation_ingress = nullptr;
        std::array<std::shared_ptr<animation::PublicationReceipt>, 8> publication_receipts{};
        animation::PublicationKind continuation_kind =
            animation::PublicationKind::AcceptedOwnerDraw;
        std::uint64_t accepted_tick = 0;
        std::unique_ptr<WorkerWindowState> worker;
        std::uint32_t edge_sides = 0;
        bool initialized = false, projected = false, has_stage = false, has_commit = false;
        bool have_bank = false;

        // WindowState owns the staged pose transaction: publish_staged() stores a validated
        // stage, promote_staged() moves it to committed exactly once. Validation and faulting
        // stay with the caller.
        void publish_staged(std::uint64_t tick,
            const HyprimateWindowPoseResultV1 &pose,
            const Frame &frame,
            const std::array<double, 2> &capture_pixels,
            const Values &values,
            const std::array<unsigned, MAX_MESHES> &index_counts,
            bool worker_index_counts) {
            if (worker_index_counts)
                staged_index_counts = index_counts;
            staged_capture_pixels = capture_pixels;
            staged = {tick, pose, frame};
            staged.frame.progress = pose.progress;
            staged_values = values;
            has_stage = true;
        }
        bool promote_staged() {
            if (!has_stage)
                return false;
            committed = staged;
            committed_values = staged_values;
            has_commit = true;
            has_stage = false;
            return true;
        }
    };
    struct CpuState {
        wasm::Instance instance;
        Values values;
        std::unique_ptr<WindowState> window;
    };

    struct Instance::Impl {
        std::unique_ptr<Impl> capture_lane;
        Impl *capture_parent = nullptr;
        bool capture_lane_role = false;
        struct WindowRoute {
            enum class PoseSource { None, Staged, Committed };
            bool promote = false;
            bool step_window_update = false;
            PoseSource pose_source = PoseSource::None;
            // Receipt selected by the planner from WindowState, borrowed for
            // the draw; null exactly when pose_source is None.
            const WindowPose *pose = nullptr;
        };
        // Typed planner (defined in GlesWindowLifecycle.cpp): owns
        // worker-pose selection and owner/replay/capture/retired admission.
        // Each plan overload is called directly for its typed request; there
        // is no dispatch on other routes and no request view.
        struct WindowRoutePlanner {
            Impl &impl;
            const Target &target;
            WindowRoute &route;
            std::string &error;

            bool plan(const gles_detail::LifecycleRequest &request,
                WindowState *window_state);
            bool plan(const gles_detail::CaptureRequest &request,
                WindowState *window_state);
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            bool plan(const gles_detail::DiagnosticSolverRequest &request,
                WindowState *window_state);
#endif

          private:
            bool admit_diagnostic_solver(WindowState &window,
                const Target &target,
                std::uint64_t expected_tick);
            bool admit_capture(WindowState &window, const Target &target);
            bool admit_owner_replay(WindowState &window,
                const Target &target,
                const gles_detail::RenderExecutionContext &execution,
                WindowDrawMode mode,
                std::uint64_t expected_tick);
        };
        // Live-simulation advance flags, grouped so the four-way
        // combination is named at the advance_live_simulation call site.
        struct LiveSimulationAdvance {
            bool live_cpu_update = false;
            bool advance_pending = false;
            bool pending_source_free = false;
            bool source_free = false;
        };
        bool advance_live_simulation(const Source &source,
            const Target &target,
            gles_detail::DrawState *guard,
            unsigned &active_blocks,
            bool &clear_final,
            const LiveSimulationAdvance &advance,
            std::string &error);
        bool budget_fits(
            std::uint64_t owned, std::uint64_t assets, std::uint64_t ancillary) const noexcept;
        std::shared_ptr<Program::Impl> owner;
        std::optional<unsigned> continuation;
        struct ContinuationState {
            HyprimateContinuationScreenV1 screen{};
            HyprimateContinuationOutputV1 output{};
            HyprimateContinuationFrameResultV1 result{};
            std::array<HyprimateContinuationDrawV1, 256> draws{};
            std::array<bool, 256> accounted{};
            std::span<const ContinuationInput> inputs{};
            std::span<const HyprimateContinuationNoticeV1> notices{};
            std::array<bool, 1024> record_read{};
            std::array<bool, animation::MAX_CONTINUATION_NOTICES> notice_read{};
            std::size_t unread_records = 0, unread_notices = 0;
            std::uint32_t records = 0, selected = 0;
            // Per-buffer uploaded prefixes for this tick; nullopt is a full
            // (or untouched) upload and imposes no prefix bound.
            std::array<std::optional<std::size_t>, MAX_BUFFERS> vertex_prefixes{};
            std::array<std::optional<std::size_t>, MAX_BUFFERS> instance_prefixes{};

            void clear_prefixes() noexcept {
                vertex_prefixes.fill(std::nullopt);
                instance_prefixes.fill(std::nullopt);
            }

            // Typed preflight for a candidate tick: validates every condition that must
            // hold before the borrowed intake is staged, returning the first public
            // error literal in the original order or nullptr on success. Records the
            // admitted record count for begin(); the caller does not re-derive it.
            const char *preflight(const ContinuationDeclaration &decl,
                const HyprimateContinuationScreenV1 &screen_in,
                const HyprimateContinuationOutputV1 &output_in,
                std::span<const ContinuationInput> inputs_in,
                std::span<const HyprimateContinuationNoticeV1> notices_in,
                std::size_t draw_capacity,
                bool have_tick,
                std::uint64_t pending_tick,
                unsigned capture_width,
                unsigned capture_height,
                std::size_t &record_count_out) const noexcept {
                if (candidate || updating || !screen_in.tick ||
                    (have_tick && screen_in.tick <= pending_tick) ||
                    !std::isfinite(screen_in.elapsed_s) || !std::isfinite(screen_in.delta_s) ||
                    screen_in.elapsed_s < 0 ||
                    (screen.tick && screen_in.elapsed_s < screen.elapsed_s) ||
                    screen_in.elapsed_s > std::numeric_limits<float>::max() ||
                    screen_in.delta_s < 0 || screen_in.delta_s > 0.25 || !screen_in.width ||
                    !screen_in.height || screen_in.width != capture_width ||
                    screen_in.height != capture_height || screen_in.reserved[0] ||
                    screen_in.reserved[1] || draw_capacity < decl.max_draws)
                    return "invalid or duplicate continuation screen tick";
                if (!std::isfinite(output_in.logical[0]) || !std::isfinite(output_in.logical[1]) ||
                    !std::isfinite(output_in.logical[2]) || !std::isfinite(output_in.logical[3]) ||
                    output_in.logical[2] <= 0 || output_in.logical[3] <= 0 ||
                    !std::isfinite(output_in.logical[0] + output_in.logical[2]) ||
                    !std::isfinite(output_in.logical[1] + output_in.logical[3]) ||
                    !std::isfinite(output_in.scale) || output_in.scale <= 0 ||
                    (output_in.special_scope &&
                        output_in.special_scope == output_in.regular_scope) ||
                    !output_in.stream_seed ||
                    (screen.tick && (output.stream_seed != output_in.stream_seed ||
                                        output.regular_scope != output_in.regular_scope ||
                                        output.special_scope != output_in.special_scope)))
                    return "invalid continuation output facts";
                std::size_t records = 0, bytes = 0;
                const auto valid_scope = [&](std::uint32_t tag) {
                    if (!tag) return !output_in.regular_scope && !output_in.special_scope;
                    return tag == output_in.regular_scope || tag == output_in.special_scope;
                };
                if (notices_in.size() > notice_read.size())
                    return "too many continuation notices";
                for (const auto &notice : notices_in) {
                    if (!notice.producer_token || !valid_scope(notice.scope_tag) ||
                        notice.kind > HYPRIMATE_CONTINUATION_OWNER_DETACHED || notice.reserved ||
                        !std::isfinite(notice.progress) || notice.progress < 0 ||
                        notice.progress > 1)
                        return "invalid continuation notice";
                }
                for (const auto &input : inputs_in) {
                    if (!input.producer_token || !valid_scope(input.scope_tag) ||
                        !std::isfinite(input.progress) || input.progress < 0 ||
                        input.progress > 1 || input.records.size() % decl.limits.stride)
                        return "invalid continuation intake metadata";
                    const auto count = input.records.size() / decl.limits.stride;
                    if (count > decl.limits.tick_records - records ||
                        input.records.size() > decl.limits.tick_bytes - bytes ||
                        !valid_continuation_records(
                            decl, static_cast<std::uint32_t>(count), input.records))
                        return "invalid continuation intake packet";
                    records += count;
                    bytes += input.records.size();
                }
                if (records > 1024) return "too many continuation records";
                record_count_out = records;
                return nullptr;
            }

            // Whether the declared passes admit the scratch-free buffer-only
            // update route. Outer instance readiness is the caller's check.
            bool has_buffer_update(const ContinuationDeclaration &decl,
                const std::vector<Pass> &passes) const noexcept {
                if (candidate || updating) return false;
                bool update = false;
                for (std::size_t i = decl.begin; i < decl.end; ++i) {
                    const auto &pass = passes[i];
                    if (pass.phase == Phase::Render) continue;
                    if (pass.cpu.empty() || !pass.kernel.empty() || pass.compute ||
                        !std::ranges::all_of(pass.outputs, [](Ref ref) {
                            return ref.kind == ResourceKind::Buffer;
                        }))
                        return false;
                    update |= pass.phase == Phase::Update;
                }
                return update;
            }

            // Typed decision for one candidate draw. Placement and mesh-output facts
            // are resolved here; the caller owns GL/environment validation, the
            // shared raster call, and each fault/clear side effect in its original
            // position. Status mirrors the original branch order exactly.
            enum class DrawPreflight { Ready, InvalidDraw, UndeclaredPlacement, WallpaperNotDeclared };
            struct DrawPreparation {
                DrawPreflight status = DrawPreflight::InvalidDraw;
                bool wallpaper = false;
                std::size_t begin = 0, end = 0;
            };
            DrawPreparation prepare_draw(unsigned draw_in,
                const ContinuationDeclaration &decl,
                const std::vector<Pass> &passes,
                bool has_borrowed_environment) noexcept {
                if (!has_unaccounted_draw(draw_in)) return {DrawPreflight::InvalidDraw, false};
                selected = draw_in;
                const auto slice = std::find_if(decl.slices.begin(), decl.slices.end(),
                    [&](const auto &item) {
                        return static_cast<unsigned>(item.placement) == draws[draw_in].placement;
                    });
                if (slice == decl.slices.end())
                    return {DrawPreflight::UndeclaredPlacement, false};
                selected_has_mesh_output = std::any_of(passes.begin() + slice->begin,
                    passes.begin() + slice->end, [](const Pass &item) {
                        return item.mesh >= 0 &&
                               std::ranges::any_of(item.outputs, [](Ref ref) {
                                   return ref.kind == ResourceKind::Output;
                               });
                    });
                const bool wallpaper = decl.wallpaper == ContinuationWallpaper::Original;
                if (!wallpaper && has_borrowed_environment)
                    return {DrawPreflight::WallpaperNotDeclared, wallpaper};
                return {DrawPreflight::Ready, wallpaper, slice->begin, slice->end};
            }

            // ContinuationState owns the candidate-tick transaction: begin() stages the
            // borrowed intake for one update, BorrowGuard/end_borrow() releases it on every
            // exit, publish_candidate() exposes the guest result, and each draw is accounted
            // exactly once before accept() retires the candidate. Rejecting drops the upload
            // prefixes; the caller faults the frame transaction.
            void begin(const HyprimateContinuationScreenV1 &screen_in,
                const HyprimateContinuationOutputV1 &output_in,
                std::span<const ContinuationInput> inputs_in,
                std::span<const HyprimateContinuationNoticeV1> notices_in,
                std::size_t record_count) noexcept {
                screen = screen_in;
                output = output_in;
                inputs = inputs_in;
                records = static_cast<std::uint32_t>(record_count);
                notices = notices_in;
                record_read.fill(false);
                notice_read.fill(false);
                unread_records = record_count;
                unread_notices = notices_in.size();
                result = {};
                result_written = false;
                clear_prefixes();
                accounted.fill(false);
                updating = true;
            }
            void end_borrow() noexcept {
                inputs = {};
                notices = {};
                updating = false;
            }
            struct BorrowGuard {
                ContinuationState &state;
                ~BorrowGuard() {
                    state.end_borrow();
                }
            };
            void publish_candidate(HyprimateContinuationFrameResultV1 &result_out,
                std::span<HyprimateContinuationDrawV1> draws_out) noexcept {
                candidate = true;
                result_out = result;
                std::copy_n(draws.begin(), result_out.draw_count, draws_out.begin());
            }
            bool has_unaccounted_draw(std::uint32_t draw) const noexcept {
                return candidate && draw < result.draw_count && !accounted[draw];
            }
            bool account_draw(std::uint32_t draw) noexcept {
                if (!has_unaccounted_draw(draw))
                    return false;
                accounted[draw] = true;
                return true;
            }
            bool accept(std::uint64_t tick) noexcept {
                if (!candidate || tick != screen.tick ||
                    !std::all_of(accounted.begin(), accounted.begin() + result.draw_count,
                        [](bool value) { return value; }))
                    return false;
                candidate = false;
                clear_prefixes();
                return true;
            }
            void reject() noexcept {
                clear_prefixes();
            }
            bool updating = false, result_written = false, candidate = false,
                 selected_has_mesh_output = false;
        };
        std::unique_ptr<ContinuationState> continuation_state;
        struct GpuResourceStore {
            gles_detail::Extent capture;
            bool armed = true;
            bool capture_storage_allocated = false;
            bool index_stream_needs_tick = false;
            std::size_t ancillary_bytes = 0;
            std::uint64_t asset_budget_bytes = 0;
            std::uint64_t retired_raster_bytes = 0;
            struct FirstOwnerStorage {
                std::uint64_t reserved_bytes = 0;
                std::uint32_t textures = 0, framebuffers = 0;
                unsigned pixel_bytes = 0;
            } first_owner;
            compute::Statistics compute_stats;
            std::vector<gles_detail::FieldPairStorage> fields;
            std::array<gles_detail::TexturePair, MAX_TEXTURES> textures;
            std::array<gles_detail::BufferPair, MAX_BUFFERS> buffers;
            std::array<gles_detail::DrawFramebuffer, MAX_PASSES> framebuffers;
            std::array<gles_detail::DepthAttachment, MAX_PASSES> depth_attachments;
            unsigned depth_count = 0;
            GLuint private_output_framebuffer = 0;
            std::uint64_t retired_depth_bytes = 0;
            struct WindowOutputDepth {
                gles_detail::Extent size{};
                GLuint framebuffer = 0, renderbuffer = 0;
                static std::uint64_t bytes(gles_detail::Extent size) noexcept {
                    return std::uint64_t{size.width} * size.height * 4;
                }
            } window_depth;
            std::array<gles_detail::VertexArray, MAX_MESHES> vaos;
            std::vector<GLenum> saved_draw_buffers;
            GLuint empty_vao = 0, feedback = 0;

            GpuResourceStore() = default;
            GpuResourceStore(const GpuResourceStore &) = delete;
            GpuResourceStore &operator=(const GpuResourceStore &) = delete;
            ~GpuResourceStore();
            void release_names() noexcept;
            void abandon() noexcept;
            bool owns_texture(GLuint name) const;
            static bool budget_fits(std::optional<std::uint64_t> limit,
                std::uint64_t owned,
                std::uint64_t assets,
                std::uint64_t ancillary) noexcept;
            GLuint texture(Ref ref,
                const Source &source,
                const std::array<GLuint, MAX_TEXTURES> &assets) const;
            compute::Field &field(Ref ref);
            GLuint buffer(Ref ref) const;
            void configure_mesh(const Program::Impl &program, unsigned index, bool create);
            static void attach_outputs(gles_detail::DrawFramebuffer &fbo,
                const Pass &pass,
                const std::array<gles_detail::TexturePair, MAX_TEXTURES> &storage);
            bool allocate(const Program::Impl &program,
                std::optional<std::uint64_t> limit,
                Statistics &stats,
                std::string &error);
            bool allocate_first_owner(const Program::Impl &program,
                gles_detail::Extent extent,
                Statistics &stats,
                std::string &error);
            bool resize_window_raster(const Program::Impl &program,
                gles_detail::Extent extent,
                std::optional<std::uint64_t> limit,
                Statistics &stats,
                std::string &error,
                std::uint64_t scratch_bytes,
                gles_detail::Extent depth_size);
            bool prepare_window_depth(gles_detail::Extent size,
                std::optional<std::uint64_t> limit,
                std::uint64_t ancillary,
                Statistics &stats,
                std::string &error);
            bool prepare_output_depth(gles_detail::Extent size,
                std::uint64_t ancillary,
                std::uint32_t groups,
                std::optional<std::uint64_t> limit,
                Statistics &stats,
                std::string &error);
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            bool diagnostic_copy_textures(
                const Program::Impl &program, const GpuResourceStore &source, std::string &error);
            bool diagnostic_read_texture(const Program::Impl &program,
                unsigned index,
                DiagnosticTextureImage &image,
                std::string &error) const;
#endif
            std::uint64_t owned_budget_bytes(std::uint64_t allocated_bytes) const noexcept {
                auto remaining = allocated_bytes;
                if (remaining > retired_raster_bytes)
                    remaining -= retired_raster_bytes;
                else
                    remaining = 0;
                if (remaining > retired_depth_bytes)
                    remaining -= retired_depth_bytes;
                else
                    remaining = 0;
                return remaining + first_owner.reserved_bytes;
            }

          private:
            bool size_storage(const Program::Impl &program,
                std::optional<std::uint64_t> limit,
                std::string &error);
            static bool prepare_framebuffer(gles_detail::DrawFramebuffer &fbo,
                const Pass &pass,
                const std::array<gles_detail::TexturePair, MAX_TEXTURES> &storage,
                GLuint depth,
                std::string &error);
            static bool clear_texture(gles_detail::PrepareState &saved,
                GLuint name,
                gles_detail::PixelFormat format,
                gles_detail::Extent size,
                Statistics &stats,
                std::string &error);
        } gpu;
        struct WasmExecutionUnit {
            std::unique_ptr<CpuState> state;
            wasm::ExecutionStatistics execution_stats;
            bool profile_enabled = false;

            WindowState *window() noexcept {
                return state ? state->window.get() : nullptr;
            }
            const WindowState *window() const noexcept {
                return state ? state->window.get() : nullptr;
            }
            wasm::ExecutionStatistics *profile_statistics() noexcept {
                return profile_enabled ? &execution_stats : nullptr;
            }
            bool initialize_cpu(const Program::Impl &program,
                std::optional<unsigned> continuation,
                std::string &error);
            bool run_cpu(const Program::Impl &program,
                GpuResourceStore &gpu,
                std::optional<unsigned> continuation,
                ContinuationState *continuation_state,
                std::uint64_t &upload_bytes,
                std::size_t index,
                unsigned iteration,
                const gles_detail::Timing &time,
                std::string &error);
            bool run_window_cpu(const Program::Impl &program,
                std::size_t index,
                const HyprimateWindowObservationV1 &observation,
                HyprimateWindowStepResultV1 *step,
                HyprimateWindowPoseResultV1 *pose,
                std::string &error,
                std::uint64_t required_parameters = 0);
            bool upload_window(const Program::Impl &program,
                const GpuResourceStore &gpu,
                std::uint64_t &upload_bytes,
                std::string &error);
            bool window_worker_owner_authorized(
                const WindowLifecycle &profile, std::uint64_t expected_tick) const noexcept;
            void commit_window_worker(const WindowLifecycle &profile) noexcept;
            void cancel_window_worker() noexcept;
            // Staged-to-committed owner promotion: publishes the staged pose, rotates the
            // handoff receipt, then consumes the worker packet via commit_window_worker().
            // The GPU store supplies index-stream counts, as in upload_window().
            void promote_window(const Program::Impl &program, GpuResourceStore &gpu);
        } guest;
        Statistics stats;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        gles_detail::SmokeDiagnosticSession diagnostics;
        bool solver_scratch = false, solver_ready = false, solver_running = false;
        bool solver_measure = false;
        DiagnosticSolverSample solver_sample;
        std::weak_ptr<Impl> solver_canonical;
        struct SmokeLiveTiming {
            unsigned frames = 0;
            bool active = false;
            std::uint64_t tick = 0;
            double observe_wall = 0, observe_cpu = 0, project_wall = 0, project_cpu = 0;
            gles_detail::Extent first_owner_extent{};
            std::uint32_t first_owner_textures = 0;
        } smoke_live;
#endif
        struct RetiredWindowRaster {
            std::uint64_t serial;
            WindowPose pose;
            Values values;
        };
        std::optional<RetiredWindowRaster> retired_window;
        bool cpu_phase_pass(
            std::size_t index, Phase phase, const gles_detail::Timing &time, std::string &error);
        bool stage_window_pose(const HyprimateWindowObservationV1 &input,
            const Frame &frame,
            const HyprimateWindowPoseResultV1 &pose,
            std::string &error);

#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        std::unique_ptr<compute::fixture::NestedCpuAdapter> benchmark_cpu;
#endif
        // Ordinary frame transaction, grouped behind one owner: a pending
        // tick is committed (and the instance primed) only after a
        // successful live advance. Window and continuation draws carry
        // their own tick state in WindowState/ContinuationState. Member
        // order and types match the former flat fields, preserving layout.
        struct FrameTransaction {
            gles_detail::Timing pending_frame, committed_frame;
            bool have_tick = false, pending = false, primed = false, faulted = false;
        };
        FrameTransaction transaction;

        bool is_retired_window() const noexcept {
            return retired_window.has_value();
        }

        ~Impl();
        std::optional<std::uint64_t> storage_limit() const noexcept;
        bool fits_window_output(unsigned width, unsigned height, std::uint64_t ancillary) const noexcept;
        bool validate_retired_raster(const gles_detail::RetiredRequest &route,
            const Source &source,
            const Target &target,
            std::string &error) const;
        struct RasterScopeInput {
            GLint current;
            bool use_feedback;
            bool output_depth;
        };
        // Concrete physical capabilities for the shared raster preflight,
        // derived once by each typed entry. No window state, route, pair,
        // retired receipt or tick crosses this boundary.
        struct RasterNeeds {
            bool advance_simulation = false;
            bool sample_source = true;
            bool require_alpha = false;
            bool update_only = false;
            bool capture_feedback = false;
            bool step_window_update = false;
            bool step_window_compute = false;
            bool externally_seeded = false;
            bool allow_private_clip = false;
            bool allow_final_viewport = false;
            bool sample_snapshot = false;
            bool sample_lower_scene = false;
            const char *rectangles_error = nullptr;
            std::optional<std::pair<std::size_t, std::size_t>> render_range;
        };
        struct RasterFacts {
            bool output_depth = false;
            std::uint32_t output_depth_groups = 0;
            bool separate_simulation = false;
            RasterScopeInput scope{0, false, false};
        };
        // Only window execution/promotion facts reach window sequencing.
        struct WindowExecutionFacts {
            const gles_detail::RetiredRequest *retired = nullptr;
            gles_detail::RenderExecutionContext *execution = nullptr;
            WindowDrawMode mode = WindowDrawMode::Replay;
            std::uint64_t expected_tick = 0;
            bool diagnostic_solver = false;
        };
        bool admit_nonwindow_raster(bool source_free, std::string &error) const;
        bool admit_window_raster_entry(const Source &source,
            const Target &target,
            WindowDrawMode mode,
            bool pair_replay_active,
            bool retired_route,
            std::string &error) const;
        bool admit_window_raster_target(const Source &source,
            const Target &target,
            const RasterFacts &facts,
            std::string &error) const;
        bool preflight_render_entry(const Source &source,
            const Target &target,
            const RasterNeeds &needs,
            RasterFacts &facts,
            std::string &error);
        bool preflight_render_resources(const Source &source,
            const Target &target,
            const RasterNeeds &needs,
            RasterFacts &facts,
            std::string &error);
        bool submit_window_raster(const Source &source,
            const Target &target,
            const WindowRoute &route,
            const WindowExecutionFacts &execution_facts,
            WindowState *window_state,
            const RasterScopeInput &raster,
            std::string &error);
        bool execute_window_render(const Source &source,
            const Target &target,
            const RasterNeeds &needs,
            RasterFacts &facts,
            const WindowRoute &route,
            const WindowExecutionFacts &execution_facts,
            WindowState *window_state,
            std::string &error);
        // Physical non-window raster scope, defined with its GL lease
        // types in GlesRuntime.cpp; the typed execute_render overloads
        // own fault and frame-commit policy.
        struct NonwindowRasterScope;
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::OrdinaryRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::SourceFreeRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::ContinuationUpdateRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::ContinuationDrawRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::LifecycleRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::CaptureRequest &request,
            std::string &error);
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::RetiredRequest &request,
            std::string &error);
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        bool execute_render(const Source &source,
            const Target &target,
            const gles_detail::DiagnosticSolverRequest &request,
            std::string &error);
#endif
        bool allocate_first_owner(gles_detail::Extent extent, std::string &error);
        bool owns_texture(GLuint name) const;
        bool validate_target(const Source &source, const Target &target, std::string &error) const;
        static void submit_mesh(const Mesh *mesh,
            unsigned count,
            unsigned instances,
            bool instanced,
            unsigned first = 0);
        bool draw(std::size_t index,
            unsigned iteration,
            const gles_detail::Timing &time,
            const Source &source,
            const Target &target,
            gles_detail::DrawState *guard,
            unsigned &active_blocks,
            bool &clear_final,
            std::string &error);
        bool dispatch_compute(std::size_t pass_index,
            unsigned iteration,
            const gles_detail::Timing &time,
            compute::Batch &batch,
            std::string &error);
        std::optional<std::pair<std::size_t, std::size_t>> phase_range(Phase phase) const;
        bool phase(Phase phase,
            const gles_detail::Timing &frame,
            const Source &source,
            const Target &target,
            gles_detail::DrawState *guard,
            unsigned &active_blocks,
            bool &clear_final,
            std::string &error,
            std::size_t start_index = 0,
            std::optional<std::pair<std::size_t, std::size_t>> render_range = std::nullopt);
    };
}  // namespace hyprimate::shader

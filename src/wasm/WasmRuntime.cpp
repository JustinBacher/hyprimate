#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <link.h>
#include <wasmtime.h>

#include "../window/ContinuationFacts.hpp"
#include "../window/PublicationReceipt.hpp"
#include "WasmModuleScan.hpp"
#include "WasmRuntime.hpp"
#include "hyprimate_continuation_v1.h"
#include "shared/ScopeExit.hpp"

namespace hyprimate::wasm {
    bool valid_worker_output_specs(std::span<const WorkerOutputSpec> specs) noexcept {
        if (specs.size() > WORKER_MAX_OUTPUTS) return false;
        std::size_t total = 0;
        for (const auto &spec : specs) {
            std::uint32_t width{};
            switch (spec.format) {
                case WorkerOutputFormat::F32:
                    if (spec.vertices) return false;
                    width = 4;
                    break;
                case WorkerOutputFormat::U16:
                    if (!spec.vertices || spec.vertices > 65'536) return false;
                    width = 2;
                    break;
                case WorkerOutputFormat::U32:
                    if (!spec.vertices) return false;
                    width = 4;
                    break;
                default:
                    return false;
            }
            if (!spec.bytes || spec.bytes % width || spec.bytes > WORKER_MAX_PAYLOAD_BYTES - total)
                return false;
            total += spec.bytes;
        }
        return true;
    }

    namespace {
        constexpr std::size_t MAX_MODULES = 16;
        constexpr std::size_t MAX_INSTANCES = 16;
        constexpr std::size_t STACK_BYTES = std::size_t{512} * 1024;
        constexpr std::size_t MAX_TABLE_ELEMENTS = 4096;
        constexpr std::size_t PAGE_BYTES = 65536;
        constexpr std::string_view IMPORT_MODULE = "hyprimate_v1";
        constexpr std::string_view WINDOW_IMPORT_MODULE = "hyprimate_window_v1";
        constexpr std::string_view WORKER_IMPORT_MODULE = "hyprimate_window_worker_v1";
        constexpr std::string_view WORKER_V3_IMPORT_MODULE = "hyprimate_window_worker_v3";
        constexpr std::string_view CONTINUATION_IMPORT_MODULE = "hyprimate_continuation_v1";
        constexpr std::string_view CONTINUATION_V2_IMPORT_MODULE = "hyprimate_continuation_v2";
        constexpr std::string_view CONTINUATION_V3_IMPORT_MODULE = "hyprimate_continuation_v3";
        constexpr std::string_view CONTINUATION_V4_IMPORT_MODULE = "hyprimate_continuation_v4";
        constexpr std::string_view MATH_IMPORT_MODULE = "hyprimate_math_v1";
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
        // The private fiber witness advances four 1/240s solver steps per call.
        constexpr std::size_t PAPER_PROBE_MATH_CALLS_PER_INVOCATION =
            4 * WORKER_MATH_CALLS_PER_QUANTUM;
#endif

        struct Reservations {
            std::mutex mutex;
            std::size_t modules{};
            std::atomic<std::size_t> instances{};
        };

        Reservations &reservations() {
            static Reservations value;
            return value;
        }

        class Reservation {
          public:
            Reservation() = default;
            explicit Reservation(bool) {
                auto &r = reservations();
                const std::lock_guard lock(r.mutex);
                auto &count = r.modules;
                constexpr auto limit = MAX_MODULES;
                if (count < limit) {
                    ++count;
                    m_held = true;
                }
            }
            ~Reservation() {
                release();
            }
            Reservation(const Reservation &) = delete;
            Reservation &operator=(const Reservation &) = delete;
            Reservation(Reservation &&other) noexcept : m_held(std::exchange(other.m_held, false)) {
            }
            Reservation &operator=(Reservation &&other) noexcept {
                if (this != &other) {
                    release();
                    m_held = std::exchange(other.m_held, false);
                }
                return *this;
            }
            [[nodiscard]] explicit operator bool() const noexcept {
                return m_held;
            }

          private:
            void release() noexcept {
                if (!m_held) return;
                auto &r = reservations();
                const std::lock_guard lock(r.mutex);
                --r.modules;
                m_held = false;
            }
            bool m_held{};
        };
        // The process-global trap handler has no C teardown; RTLD_NODELETE keeps it mapped after
        // engine and store RAII destruction.
        bool pin_wasmtime_library(std::string &error) {
            Dl_info info{};
            const auto *symbol = reinterpret_cast<const void *>(&wasm_engine_new_with_config);
            if (dladdr(symbol, &info) == 0 || !info.dli_fname) {
                error = "Unable to locate the Wasmtime shared library";
                return false;
            }
            void *handle = dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NOW | RTLD_NODELETE);
            if (!handle) {
                const char *detail = dlerror();
                error = detail ? detail : "Unable to pin the Wasmtime shared library";
                return false;
            }
            if (dlclose(handle) != 0) {
                const char *detail = dlerror();
                error = detail ? detail : "Unable to release the Wasmtime loader reference";
                return false;
            }
            return true;
        }

        struct Engine {
            wasm_engine_t *value{};
            std::string error;
            Engine() {
                if (!pin_wasmtime_library(error)) return;
                wasm_config_t *config = wasm_config_new();
                if (!config) {
                    error = "Wasmtime configuration allocation failed";
                    return;
                }
                wasmtime_config_consume_fuel_set(config, true);
#ifdef WASMTIME_FEATURE_ASYNC
                wasmtime_config_async_stack_size_set(config, std::size_t{2} * 1024 * 1024);
#endif
                wasmtime_config_max_wasm_stack_set(config, STACK_BYTES);
                wasmtime_config_wasm_simd_set(config, true);
                wasmtime_config_wasm_memory64_set(config, false);
                // Metadata for the exported memory covers the whole module only
                // while Wasmtime rejects modules with additional hidden memories.
                wasmtime_config_wasm_multi_memory_set(config, false);
                wasmtime_config_memory_reservation_set(
                    config, static_cast<std::uint64_t>(MEMORY_BYTES));
#ifdef WASMTIME_FEATURE_THREADS
                wasmtime_config_wasm_threads_set(config, false);
#endif
                wasmtime_config_shared_memory_set(config, false);
#ifdef WASMTIME_FEATURE_GC
                wasmtime_config_wasm_gc_set(config, false);
#endif
#ifdef WASMTIME_FEATURE_COMPONENT_MODEL_ASYNC
                wasmtime_config_wasm_component_model_async_set(config, false);
#endif
#ifdef WASMTIME_FEATURE_COMPONENT_MODEL
                wasmtime_config_wasm_component_model_set(config, false);
#endif
#ifdef WASMTIME_FEATURE_PARALLEL_COMPILATION
                wasmtime_config_parallel_compilation_set(config, false);
#endif
                value = wasm_engine_new_with_config(config);
                if (!value) error = "Wasmtime engine creation failed";
            }
            ~Engine() {
                if (value) wasm_engine_delete(value);
            }
        };

        Engine &engine() {
            static Engine value;
            return value;
        }

#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
        Engine &paper_probe_engine() {
            static Engine value;
            return value;
        }
#endif

        Engine &engine_for(ImportProfile profile) {
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            if (profile == ImportProfile::PaperOpenFiberProbe) return paper_probe_engine();
#else
            (void)profile;
#endif
            return engine();
        }

        std::mutex &compiler_mutex() {
            static std::mutex value;
            return value;
        }

        struct WasmErrorDelete {
            void operator()(wasmtime_error_t *p) const noexcept {
                if (p) wasmtime_error_delete(p);
            }
        };
        struct TrapDelete {
            void operator()(wasm_trap_t *p) const noexcept {
                if (p) wasm_trap_delete(p);
            }
        };
        std::string error_message(wasmtime_error_t *error) {
            const std::unique_ptr<wasmtime_error_t, WasmErrorDelete> owned(error);
            wasm_name_t message;
            wasm_name_new_empty(&message);
            wasmtime_error_message(error, &message);
            const hyprimate::ScopeExit messageGuard{[&] noexcept { wasm_name_delete(&message); }};
            std::string result;
            if (message.size != 0)
                result.assign(reinterpret_cast<const char *>(message.data), message.size);
            return result.empty() ? "Wasmtime operation failed" : result;
        }

        std::string trap_message(wasm_trap_t *trap) {
            const std::unique_ptr<wasm_trap_t, TrapDelete> owned(trap);
            wasm_name_t message;
            wasm_name_new_empty(&message);
            wasm_trap_message(trap, &message);
            const hyprimate::ScopeExit messageGuard{[&] noexcept { wasm_name_delete(&message); }};
            std::string result;
            if (message.size != 0)
                result.assign(reinterpret_cast<const char *>(message.data), message.size);
            return result.empty() ? "WebAssembly execution trapped" : result;
        }

        std::string_view wasm_name(const wasm_name_t &name) noexcept {
            if (!name.data || name.size == 0) return {};
            return {reinterpret_cast<const char *>(name.data), name.size};
        }

        struct ValTypeDelete {
            void operator()(wasm_valtype_t *value) const noexcept {
                if (value) wasm_valtype_delete(value);
            }
        };

        bool scalar_signature(const wasm_functype_t *type,
            std::size_t expected_params,
            wasm_valkind_t kind,
            bool no_result = false) noexcept {
            if (!type) return false;
            const std::unique_ptr<wasm_valtype_t, ValTypeDelete> value(wasm_valtype_new(kind));
            if (!value) return false;
            const auto *params = wasm_functype_params(type);
            const auto *results = wasm_functype_results(type);
            if (params->size != expected_params || results->size != (no_result ? 0U : 1U) ||
                (!no_result && !wasmtime_wasm_valtype_equal(results->data[0], value.get())))
                return false;
            for (std::size_t i = 0; i < params->size; ++i)
                if (!wasmtime_wasm_valtype_equal(params->data[i], value.get())) return false;
            return true;
        }

        enum class MathOperation { None, Sin, Cos, Exp, Expm1, Atan2, Hypot, Hypot3, Pow, Batch };

        struct ImportSpec {
            std::string_view module, name;
            std::size_t arity;
            Operation operation{};
            bool legacy{}, window{};
            MathOperation math{};

            wasm_valkind_t kind() const noexcept {
                return math == MathOperation::None || math == MathOperation::Batch ? WASM_I32
                                                                                   : WASM_F64;
            }
        };
        constexpr std::array<ImportSpec, 48> IMPORT_SPECS{{
            {IMPORT_MODULE, "frame", 1, Operation::Frame, true, false},
            {IMPORT_MODULE, "parameter", 2, Operation::Parameter, true, true},
            {IMPORT_MODULE, "set_parameter", 2, Operation::SetParameter, true, true},
            {IMPORT_MODULE, "set_parameters", 3, Operation::SetParameter, true, true},
            {IMPORT_MODULE, "output_info", 2, Operation::OutputInfo, true, true},
            {IMPORT_MODULE, "upload", 3, Operation::Upload, true, false},
            {IMPORT_MODULE, "upload_indices", 3, Operation::UploadIndices, true, false},
            {WINDOW_IMPORT_MODULE, "observation", 1, Operation::WindowObservation, false, true},
            {WINDOW_IMPORT_MODULE, "step_result", 1, Operation::WindowStepResult, false, true},
            {WINDOW_IMPORT_MODULE, "pose_result", 1, Operation::WindowPoseResult, false, true},
            {WINDOW_IMPORT_MODULE, "stage_output", 3, Operation::WindowStageOutput, false, true},
            {WINDOW_IMPORT_MODULE,
                "last_promoted_tick",
                1,
                Operation::WindowLastPromotedTick,
                false,
                true},
            {WINDOW_IMPORT_MODULE, "edge_sides", 0, Operation::WindowEdgeSides, false, false},
            {WINDOW_IMPORT_MODULE, "output_layout", 1, Operation::WindowOutputLayout, false, true},
            {WORKER_IMPORT_MODULE, "job", 1, Operation::WorkerJob, false, false},
            {WORKER_IMPORT_MODULE, "result", 1, Operation::WorkerResult, false, false},
            {WORKER_V3_IMPORT_MODULE, "publication", 1, Operation::WorkerPublication, false, false},
            {WORKER_V3_IMPORT_MODULE,
                "scene_serial",
                1,
                Operation::WorkerSceneSerial,
                false,
                false},
            {WORKER_V3_IMPORT_MODULE,
                "stage_handoff",
                2,
                Operation::WorkerStageHandoff,
                false,
                false},
            {WORKER_V3_IMPORT_MODULE,
                "read_handoff",
                2,
                Operation::WorkerReadHandoff,
                false,
                false},
            {WORKER_V3_IMPORT_MODULE, "obstacles", 1, Operation::WorkerObstacles, false, false},
            {CONTINUATION_IMPORT_MODULE,
                "stage_records",
                3,
                Operation::ContinuationStageRecords,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "record_count",
                0,
                Operation::ContinuationRecordCount,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "read_records",
                3,
                Operation::ContinuationReadRecords,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "frame_result",
                1,
                Operation::ContinuationFrameResult,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE, "screen", 1, Operation::ContinuationScreen, false, false},
            {CONTINUATION_IMPORT_MODULE, "output", 1, Operation::ContinuationOutput, false, false},
            {CONTINUATION_IMPORT_MODULE,
                "can_stage",
                1,
                Operation::ContinuationCanStage,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "record_info",
                3,
                Operation::ContinuationRecordInfo,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "observe_geometry",
                1,
                Operation::ContinuationObserveGeometry,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "notice_count",
                0,
                Operation::ContinuationNoticeCount,
                false,
                false},
            {CONTINUATION_IMPORT_MODULE,
                "read_notices",
                3,
                Operation::ContinuationReadNotices,
                false,
                false},
            {CONTINUATION_V2_IMPORT_MODULE,
                "stage_records",
                3,
                Operation::ContinuationStageRecordsV2,
                false,
                false},
            {CONTINUATION_V2_IMPORT_MODULE,
                "publication_result",
                2,
                Operation::ContinuationPublicationResult,
                false,
                false},
            {CONTINUATION_V3_IMPORT_MODULE,
                "source_token",
                2,
                Operation::ContinuationSourceToken,
                false,
                false},
            {CONTINUATION_V3_IMPORT_MODULE,
                "stage_records",
                3,
                Operation::ContinuationStageRecordsV3,
                false,
                false},
            {CONTINUATION_V4_IMPORT_MODULE,
                "stage_records",
                3,
                Operation::ContinuationStageRecordsV4,
                false,
                false},
            {CONTINUATION_V4_IMPORT_MODULE,
                "publication_result",
                2,
                Operation::ContinuationPublicationResultV4,
                false,
                false},
            {CONTINUATION_V4_IMPORT_MODULE,
                "acknowledge",
                2,
                Operation::ContinuationAcknowledgeV4,
                false,
                false},
            {MATH_IMPORT_MODULE, "sin", 1, {}, false, false, MathOperation::Sin},
            {MATH_IMPORT_MODULE, "cos", 1, {}, false, false, MathOperation::Cos},
            {MATH_IMPORT_MODULE, "exp", 1, {}, false, false, MathOperation::Exp},
            {MATH_IMPORT_MODULE, "expm1", 1, {}, false, false, MathOperation::Expm1},
            {MATH_IMPORT_MODULE, "atan2", 2, {}, false, false, MathOperation::Atan2},
            {MATH_IMPORT_MODULE, "hypot", 2, {}, false, false, MathOperation::Hypot},
            {MATH_IMPORT_MODULE, "hypot3", 3, {}, false, false, MathOperation::Hypot3},
            {MATH_IMPORT_MODULE, "pow", 2, {}, false, false, MathOperation::Pow},
            {MATH_IMPORT_MODULE, "batch", 4, {}, false, false, MathOperation::Batch},
        }};

        bool worker_v3_profile(ImportProfile profile) noexcept {
            return profile == ImportProfile::WindowWorkerV3 ||
                   profile == ImportProfile::WindowWorkerV3Obstacles;
        }
        bool worker_profile(ImportProfile profile) noexcept {
            return profile == ImportProfile::WindowWorkerV1 ||
                   profile == ImportProfile::WindowWorkerResizeV2 || worker_v3_profile(profile);
        }

        bool handoff_profile(ImportProfile profile) noexcept {
            return profile == ImportProfile::WindowLifecycleHandoffV1 ||
                   profile == ImportProfile::WindowLifecycleHandoffEdgeSidesV1;
        }

        bool lifecycle_profile(ImportProfile profile) noexcept {
            return profile == ImportProfile::WindowLifecycleV1 ||
                   profile == ImportProfile::WindowLifecycleEdgeSidesV1 || handoff_profile(profile);
        }

        constexpr bool continuation_import(const ImportSpec &spec) noexcept {
            return spec.module == CONTINUATION_IMPORT_MODULE ||
                   spec.module == CONTINUATION_V2_IMPORT_MODULE ||
                   spec.module == CONTINUATION_V3_IMPORT_MODULE ||
                   spec.module == CONTINUATION_V4_IMPORT_MODULE;
        }

        constexpr bool consumer_import(const ImportSpec &spec) noexcept {
            return continuation_import(spec) || spec.math != MathOperation::None ||
                   (spec.module == IMPORT_MODULE && spec.legacy &&
                       spec.operation != Operation::Frame);
        }

        bool allowed(
            const ImportSpec &spec, ImportProfile profile, bool continuations = false) noexcept {
            if (spec.module == CONTINUATION_V3_IMPORT_MODULE)
                return continuations && worker_v3_profile(profile);
            if (continuation_import(spec)) return continuations;
            // Consumer CPU passes use the bounded ordinary upload/parameter API;
            // the active host callback still rejects it in producer-only phases.
            if (continuations && spec.legacy && spec.operation != Operation::Frame) return true;
            if (spec.math != MathOperation::None) {
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
                if (profile == ImportProfile::PaperOpenFiberProbe) return true;
#endif
                return lifecycle_profile(profile) || worker_profile(profile);
            }
            if (spec.module == WORKER_V3_IMPORT_MODULE) {
                if (spec.operation == Operation::WorkerObstacles)
                    return profile == ImportProfile::WindowWorkerV3Obstacles;
                if (worker_v3_profile(profile)) return true;
                return handoff_profile(profile) && spec.operation == Operation::WorkerStageHandoff;
            }
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            if (profile == ImportProfile::PaperOpenFiberProbe)
                return spec.operation == Operation::WindowObservation ||
                       spec.operation == Operation::WindowStageOutput;
#endif
            if (worker_profile(profile))
                return spec.operation == Operation::Parameter ||
                       spec.operation == Operation::OutputInfo ||
                       spec.operation == Operation::WindowPoseResult ||
                       spec.operation == Operation::WindowStageOutput ||
                       spec.operation == Operation::WorkerJob ||
                       spec.operation == Operation::WorkerResult;
            if (spec.operation == Operation::WindowEdgeSides)
                return profile == ImportProfile::WindowLifecycleEdgeSidesV1 ||
                       profile == ImportProfile::WindowLifecycleHandoffEdgeSidesV1;
            return profile == ImportProfile::Legacy ? spec.legacy
                                                    : lifecycle_profile(profile) && spec.window;
        }

        std::expected<void, std::string> validate_module(const wasmtime_module_t *module,
            std::span<const std::string_view> required,
            ImportProfile profile,
            bool continuations,
            std::optional<std::uint64_t> &declared_max_memory_bytes) {
            wasm_importtype_vec_t imports;
            wasm_exporttype_vec_t exports;
            wasm_importtype_vec_new_empty(&imports);
            wasm_exporttype_vec_new_empty(&exports);
            wasmtime_module_imports(module, &imports);
            wasmtime_module_exports(module, &exports);

            for (std::size_t i = 0; i < imports.size; ++i) {
                const auto *import = imports.data[i];
                const auto moduleName = wasm_name(*wasm_importtype_module(import));
                const auto importName = wasm_name(*wasm_importtype_name(import));
                const auto *type = wasm_importtype_type(import);
                const ImportSpec *spec{};
                for (const auto &candidate : IMPORT_SPECS)
                    if (candidate.module == moduleName && candidate.name == importName &&
                        allowed(candidate, profile, continuations)) {
                        spec = &candidate;
                        break;
                    }
                if (!spec || wasm_externtype_kind(type) != WASM_EXTERN_FUNC ||
                    !scalar_signature(wasm_externtype_as_functype_const(type),
                        spec->arity,
                        spec->kind(),
                        spec->math == MathOperation::Batch)) {
                    wasm_importtype_vec_delete(&imports);
                    wasm_exporttype_vec_delete(&exports);
                    return std::unexpected("Module has an unsupported or incorrectly typed import");
                }
            }

            std::size_t memories{};
            for (std::size_t i = 0; i < exports.size; ++i) {
                const auto *item = exports.data[i];
                const auto name = wasm_name(*wasm_exporttype_name(item));
                const auto *type = wasm_exporttype_type(item);
                if (wasm_externtype_kind(type) == WASM_EXTERN_MEMORY) {
                    ++memories;
                    const auto *memory_type = wasm_externtype_as_memorytype_const(type);
                    const auto minimum = wasmtime_memorytype_minimum(memory_type);
                    if (name != "memory" || wasmtime_memorytype_is64(memory_type) ||
                        wasmtime_memorytype_isshared(memory_type) ||
                        minimum > MEMORY_BYTES / PAGE_BYTES) {
                        wasm_importtype_vec_delete(&imports);
                        wasm_exporttype_vec_delete(&exports);
                        return std::unexpected(
                            "Module memory must be one exported wasm32 memory within the "
                            "configured limit");
                    }
                    std::uint64_t maximum{};
                    if (wasmtime_memorytype_maximum(memory_type, &maximum))
                        declared_max_memory_bytes =
                            maximum * wasmtime_memorytype_page_size(memory_type);
                }
            }
            if (memories != 1) {
                wasm_importtype_vec_delete(&imports);
                wasm_exporttype_vec_delete(&exports);
                return std::unexpected("Module must export exactly one linear memory named memory");
            }

            for (std::size_t i = 0; i < required.size(); ++i) {
                const wasm_exporttype_t *found{};
                for (std::size_t j = 0; j < exports.size; ++j) {
                    if (wasm_name(*wasm_exporttype_name(exports.data[j])) == required[i]) {
                        found = exports.data[j];
                        break;
                    }
                }
                if (!found ||
                    wasm_externtype_kind(wasm_exporttype_type(found)) != WASM_EXTERN_FUNC ||
                    !scalar_signature(
                        wasm_externtype_as_functype_const(wasm_exporttype_type(found)),
                        0,
                        WASM_I32)) {
                    wasm_importtype_vec_delete(&imports);
                    wasm_exporttype_vec_delete(&exports);
                    return std::unexpected(
                        "Required export is missing or does not have signature () -> i32");
                }
            }
            wasm_importtype_vec_delete(&imports);
            wasm_exporttype_vec_delete(&exports);
            return {};
        }

        struct CallbackBinding;
        struct InstanceState {
            wasmtime_store_t *store{};
            wasmtime_context_t *context{};
            wasmtime_memory_t memory{};
            wasmtime_instance_t instance{};
            std::vector<wasmtime_func_t> functions;
            Host host{};
            WindowHost window_host{};
            ImportProfile import_profile{ImportProfile::Legacy};
            const ContinuationInvocation *continuation{};
            bool continuation_enabled{};
            bool consumer_store{};
            std::uint32_t worker_publication_bytes{};
            void *host_context{};
            std::size_t calls{};
            std::size_t math_calls{};
            std::size_t math_host_calls{};
            std::size_t transferred{};
            bool tick_active{};
            bool busy{};
            struct StagedRange {
                std::uint32_t offset{}, size{};
            };
            std::array<StagedRange, HOST_CALLS_PER_TICK> staged{};
            std::size_t staged_count{};
            bool readable{};
            std::uint64_t *host_ns{};
            bool worker_faulted{}, worker_started{}, worker_complete{};
            std::uint64_t worker_serial{};
            HyprimateWindowObservationV1 worker_identity{};
            std::array<HyprimateParameterV1, 64> worker_parameters{};
            std::size_t worker_parameter_count{};
        };
        struct WorkerCall {
            HyprimateWindowWorkerJobV1 job{};
            std::span<const HyprimateParameterV1> parameters;
            std::span<const WorkerOutputSpec> specs;
            const WorkerExchange *exchange{};
            InstanceState::StagedRange handoff{};
            bool read_publication{}, wrote_handoff{}, read_handoff{};
            HyprimateWindowPoseResultV1 pose{};
            HyprimateWindowWorkerResultV1 result{};
            std::array<InstanceState::StagedRange, WORKER_MAX_OUTPUTS> ranges{};
            std::array<WorkerPacket::Continuation, WORKER_MAX_CONTINUATIONS> continuations{};
            std::uint32_t outputs{};
            bool read_job{}, wrote_result{}, wrote_pose{};
        };
        struct WorkerInvocation {
            WorkerCall call;
            std::array<std::uint16_t, WORKER_MAX_CONTINUATIONS> continuation_strides{};
            ContinuationInvocation continuation{};
            WorkerPacket *packet{};
            std::span<std::byte> storage;
            std::chrono::steady_clock::time_point deadline{};
            std::uint64_t fuel_limit{};
            ExecutionStatistics *profile{};
            std::chrono::steady_clock::time_point started{};
        };

        struct CallbackBinding {
            InstanceState *state;
            const ImportSpec *spec;
        };

        using SteadyClock = std::chrono::steady_clock;
        std::uint64_t elapsed_ns(
            SteadyClock::time_point start, SteadyClock::time_point end) noexcept {
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        }

        class CallbackTimer {
          public:
            explicit CallbackTimer(std::uint64_t *total) noexcept : m_total(total) {
                if (m_total) m_start = SteadyClock::now();
            }
            ~CallbackTimer() {
                if (m_total) *m_total += elapsed_ns(m_start, SteadyClock::now());
            }

          private:
            std::uint64_t *m_total{};
            SteadyClock::time_point m_start{};
        };

        wasm_trap_t *callback_trap(std::string_view message) noexcept {
            return wasmtime_trap_new(message.data(), message.size());
        }

        wasm_trap_t *producer_import_on_consumer(void *,
            wasmtime_caller_t *,
            const wasmtime_val_t *,
            std::size_t,
            wasmtime_val_t *,
            std::size_t) noexcept {
            return callback_trap("Producer import unavailable in a consumer Store");
        }

        double evaluate_math(MathOperation operation, double x, double y, double z) noexcept {
            switch (operation) {
                case MathOperation::Sin:
                    return std::sin(x);
                case MathOperation::Cos:
                    return std::cos(x);
                case MathOperation::Exp:
                    return std::exp(x);
                case MathOperation::Expm1:
                    return std::expm1(x);
                case MathOperation::Atan2:
                    return std::atan2(x, y);
                case MathOperation::Hypot:
                    return std::hypot(x, y);
                case MathOperation::Hypot3:
                    return std::hypot(x, y, z);
                case MathOperation::Pow:
                    return std::pow(x, y);
                default:
                    return 0;
            }
        }

        std::uint64_t load_le64(const std::uint8_t *p) noexcept {
            std::uint64_t value = 0;
            std::memcpy(&value, p, sizeof value);
            if constexpr (std::endian::native == std::endian::big) value = std::byteswap(value);
            return value;
        }
        void store_le64(std::uint8_t *p, std::uint64_t value) noexcept {
            if constexpr (std::endian::native == std::endian::big) value = std::byteswap(value);
            std::memcpy(p, &value, sizeof value);
        }

        // NOLINTNEXTLINE(misc-const-correctness): C ABI callback
        wasm_trap_t *math_callback(void *environment,
            wasmtime_caller_t *,
            const wasmtime_val_t *args,
            std::size_t nargs,
            wasmtime_val_t *results,
            std::size_t nresults) noexcept {
            const auto &binding = *static_cast<const CallbackBinding *>(environment);
            auto &state = *binding.state;
            // NOLINTNEXTLINE(misc-const-correctness): reassigned under probe
            bool math_admitted =
                lifecycle_profile(state.import_profile) || worker_profile(state.import_profile);
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            math_admitted =
                math_admitted || state.import_profile == ImportProfile::PaperOpenFiberProbe;
#endif
            if (!state.tick_active || !state.busy || !math_admitted)
                return callback_trap(
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
                    "Math callback requires an active lifecycle, worker, or Paper probe call"
#else
                    "Math callback requires an active lifecycle or worker call"
#endif
                );
            const bool batch = binding.spec->math == MathOperation::Batch;
            if (!args || (!batch && !results) || nargs != binding.spec->arity ||
                nresults != (batch ? 0U : 1U))
                return callback_trap("Invalid math callback arguments");
            std::size_t limit = lifecycle_profile(state.import_profile)
                                    ? LIFECYCLE_MATH_CALLS_PER_TICK
                                    : WORKER_MATH_CALLS_PER_QUANTUM;
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            if (state.import_profile == ImportProfile::PaperOpenFiberProbe)
                limit = PAPER_PROBE_MATH_CALLS_PER_INVOCATION;
#endif
#ifdef WASMTIME_FEATURE_ASYNC
            if (worker_profile(state.import_profile)) limit *= MAX_WORKER_QUANTA;
#endif
            if (state.math_host_calls >= limit) return callback_trap("Math call budget exceeded");
            ++state.math_host_calls;
            if (batch) {
                for (std::size_t i = 0; i < 4; ++i)
                    if (args[i].kind != WASMTIME_I32)
                        return callback_trap("Invalid math batch arguments");
                const auto op = static_cast<std::uint32_t>(args[0].of.i32);
                const auto input = static_cast<std::uint32_t>(args[1].of.i32);
                const auto output = static_cast<std::uint32_t>(args[2].of.i32);
                const auto count = static_cast<std::uint32_t>(args[3].of.i32);
                if (op < 1 || op > 8 || count > 512)
                    return callback_trap("Invalid math batch operation or count");
                const std::size_t arity = op <= 4 ? 1 : op == 7 ? 3 : 2;
                const std::size_t inputBytes = std::size_t{count} * arity * sizeof(double);
                const std::size_t outputBytes = std::size_t{count} * sizeof(double);
                const auto size = wasmtime_memory_data_size(state.context, &state.memory);
                if (input > size || inputBytes > size - input || output > size ||
                    outputBytes > size - output)
                    return callback_trap("Math batch memory range out of bounds");
                if (count && std::size_t{input} < std::size_t{output} + outputBytes &&
                    std::size_t{output} < std::size_t{input} + inputBytes)
                    return callback_trap("Math batch ranges overlap");
                if (count > limit - state.math_calls)
                    return callback_trap("Math call budget exceeded");
                if (!count) return nullptr;
                auto *memory = wasmtime_memory_data(state.context, &state.memory);
                for (std::size_t i = 0; i < count; ++i) {
                    double values[3]{};
                    for (std::size_t j = 0; j < arity; ++j) {
                        values[j] =
                            std::bit_cast<double>(load_le64(memory + input + (i * arity + j) * 8));
                        if (!std::isfinite(values[j])) {
                            ++state.math_calls;
                            return callback_trap("Math callback requires finite f64 arguments");
                        }
                    }
                    ++state.math_calls;
                    const double value = evaluate_math(
                        static_cast<MathOperation>(op), values[0], values[1], values[2]);
                    if (!std::isfinite(value))
                        return callback_trap("Math callback produced a non-finite result");
                    store_le64(memory + output + i * 8, std::bit_cast<std::uint64_t>(value));
                }
                return nullptr;
            }
            if (state.math_calls >= limit) return callback_trap("Math call budget exceeded");
            ++state.math_calls;
            for (std::size_t i = 0; i < nargs; ++i)
                if (args[i].kind != WASMTIME_F64 || !std::isfinite(args[i].of.f64))
                    return callback_trap("Math callback requires finite f64 arguments");

            const double value = evaluate_math(binding.spec->math,
                args[0].of.f64,
                nargs > 1 ? args[1].of.f64 : 0,
                nargs > 2 ? args[2].of.f64 : 0);
            if (!std::isfinite(value))
                return callback_trap("Math callback produced a non-finite result");
            results[0].kind = WASMTIME_F64;
            results[0].of.f64 = value;
            return nullptr;
        }

        wasm_trap_t *host_callback(void *environment,
            wasmtime_caller_t *caller,
            const wasmtime_val_t *args,
            std::size_t nargs,
            wasmtime_val_t *results,
            std::size_t nresults) noexcept {
            const auto *binding = static_cast<CallbackBinding *>(environment);
            auto *state = binding ? binding->state : nullptr;
            const CallbackTimer timer(state ? state->host_ns : nullptr);
            if (!state || (!state->host && !state->window_host) || !state->tick_active ||
                (!args && nargs != 0) || !results || nresults != 1)
                return callback_trap("Invalid host callback state");
            const auto operation = binding->spec->operation;
            if (operation == Operation::ContinuationCanStage) {
                if (nargs != 1 || !state->window_host || state->calls >= HOST_CALLS_PER_TICK)
                    return callback_trap("Invalid continuation availability query");
                ++state->calls;
                std::int32_t result = 0;
                const auto slot = static_cast<std::uint32_t>(args[0].of.i32);
                if (state->continuation &&
                    state->continuation->phase != ContinuationPhase::ConsumerUpdate &&
                    slot < state->continuation->strides.size()) {
                    try {
                        result = state->window_host(state->host_context, operation, slot, 0, {});
                    } catch (...) {
                        return callback_trap("Host callback threw an exception");
                    }
                    if (result != 0 && result != 1)
                        return callback_trap("Invalid continuation availability result");
                }
                results[0].kind = WASMTIME_I32;
                results[0].of.i32 = result;
                return nullptr;
            }
            const bool continuation = continuation_import(*binding->spec);
            if (continuation &&
                (!state->continuation ||
                    (operation == Operation::ContinuationStageRecords ||
                                operation == Operation::ContinuationStageRecordsV2 ||
                                operation == Operation::ContinuationStageRecordsV3 ||
                                operation == Operation::ContinuationStageRecordsV4 ||
                                operation == Operation::ContinuationPublicationResultV4 ||
                                operation == Operation::ContinuationAcknowledgeV4 ||
                                operation == Operation::ContinuationSourceToken ||
                                operation == Operation::ContinuationPublicationResult
                            ? (state->continuation->phase != ContinuationPhase::ProducerProject &&
                                  state->continuation->phase != ContinuationPhase::ProducerObserve)
                        : operation == Operation::ContinuationObserveGeometry
                            ? (state->continuation->phase != ContinuationPhase::ProducerObserve &&
                                  state->continuation->phase != ContinuationPhase::ProducerProject)
                            : state->continuation->phase != ContinuationPhase::ConsumerUpdate)))
                return callback_trap("Continuation import unavailable in this phase");
            const bool countRecords = operation == Operation::ContinuationRecordCount ||
                                      operation == Operation::ContinuationNoticeCount;
            const bool continuationRange = operation == Operation::ContinuationStageRecords ||
                                           operation == Operation::ContinuationStageRecordsV2 ||
                                           operation == Operation::ContinuationStageRecordsV3 ||
                                           operation == Operation::ContinuationStageRecordsV4 ||
                                           operation == Operation::ContinuationReadRecords ||
                                           operation == Operation::ContinuationRecordInfo ||
                                           operation == Operation::ContinuationReadNotices;
            const bool edgeSides = operation == Operation::WindowEdgeSides;
            const bool handoff = operation == Operation::WorkerStageHandoff ||
                                 operation == Operation::WorkerReadHandoff;
            const bool upload = operation == Operation::Upload ||
                                operation == Operation::UploadIndices ||
                                operation == Operation::WindowStageOutput;
            const bool parameterBatch =
                binding->spec->name == "set_parameters" && binding->spec->module == IMPORT_MODULE;
            const bool record =
                operation == Operation::Frame || operation == Operation::WindowObservation ||
                operation == Operation::WindowStepResult ||
                operation == Operation::WindowPoseResult ||
                operation == Operation::WindowLastPromotedTick ||
                operation == Operation::WindowOutputLayout || operation == Operation::WorkerJob ||
                operation == Operation::WorkerResult || operation == Operation::WorkerPublication ||
                operation == Operation::WorkerObstacles ||
                operation == Operation::WorkerSceneSerial ||
                operation == Operation::ContinuationFrameResult ||
                operation == Operation::ContinuationScreen ||
                operation == Operation::ContinuationOutput ||
                operation == Operation::ContinuationObserveGeometry;
            const std::size_t requiredArgs = edgeSides || countRecords                       ? 0
                                             : record                                        ? 1
                                             : upload || continuationRange || parameterBatch ? 3
                                                                                             : 2;
            if (nargs != requiredArgs ||
                ((edgeSides || countRecords || continuation) && !state->window_host))
                return callback_trap("Invalid host callback arguments");
            if (state->calls >= HOST_CALLS_PER_TICK)
                return callback_trap("Host call budget exceeded");
            ++state->calls;
            if (edgeSides || countRecords) {
                try {
                    const auto result =
                        state->window_host(state->host_context, operation, 0, 0, {});
                    if (result < 0) return callback_trap("Host operation failed");
                    results[0].kind = WASMTIME_I32;
                    results[0].of.i32 = result;
                    return nullptr;
                } catch (...) {
                    return callback_trap("Host callback threw an exception");
                }
            }

            auto *context = wasmtime_caller_context(caller);
            auto *base = wasmtime_memory_data(context, &state->memory);
            const auto memorySize = wasmtime_memory_data_size(context, &state->memory);

            const auto ptr = static_cast<std::uint32_t>(args[record || handoff ? 0 : 1].of.i32);
            std::uint32_t slot{};
            std::uint32_t length{};
            if (record) {
                length = static_cast<std::uint32_t>(
                    operation == Operation::Frame               ? FRAME_BYTES
                    : operation == Operation::WindowObservation ? WINDOW_OBSERVATION_BYTES
                    : operation == Operation::WindowOutputLayout
                        ? sizeof(HyprimateWindowOutputLayoutV1)
                    : operation == Operation::WindowStepResult ? WINDOW_STEP_RESULT_BYTES
                    : operation == Operation::WindowPoseResult ? WINDOW_POSE_RESULT_BYTES
                    : operation == Operation::WorkerJob        ? sizeof(HyprimateWindowWorkerJobV1)
                    : operation == Operation::WorkerResult ? sizeof(HyprimateWindowWorkerResultV1)
                    : operation == Operation::WorkerPublication ? state->worker_publication_bytes
                    : operation == Operation::WorkerSceneSerial ? sizeof(std::uint64_t)
                    : operation == Operation::ContinuationFrameResult
                        ? sizeof(HyprimateContinuationFrameResultV1)
                    : operation == Operation::ContinuationScreen
                        ? sizeof(HyprimateContinuationScreenV1)
                    : operation == Operation::ContinuationOutput
                        ? sizeof(HyprimateContinuationOutputV1)
                    : operation == Operation::ContinuationObserveGeometry
                        ? sizeof(HyprimateContinuationObserveGeometryV1)
                    : operation == Operation::WorkerObstacles
                        ? sizeof(HyprimateWindowWorkerObstaclesV3)
                        : WINDOW_LAST_PROMOTED_TICK_BYTES);
            } else if (handoff) {
                length = static_cast<std::uint32_t>(args[1].of.i32);
            } else if (continuationRange) {
                slot = static_cast<std::uint32_t>(args[0].of.i32);
                const auto count = static_cast<std::uint32_t>(args[2].of.i32);
                const auto &strides = state->continuation->strides;
                const bool stage = operation == Operation::ContinuationStageRecords ||
                                   operation == Operation::ContinuationStageRecordsV2 ||
                                   operation == Operation::ContinuationStageRecordsV3 ||
                                   operation == Operation::ContinuationStageRecordsV4;
                const auto index = stage ? slot : 0;
                const auto stride = operation == Operation::ContinuationRecordInfo
                                        ? sizeof(HyprimateContinuationRecordInfoV1)
                                    : operation == Operation::ContinuationReadNotices
                                        ? sizeof(HyprimateContinuationNoticeV1)
                                        : (index < strides.size() ? strides[index] : 0);
                if (!stride || stride % 4 || count == 0 ||
                    count > (stage ? 256U
                                : operation == Operation::ContinuationReadNotices
                                    ? animation::MAX_CONTINUATION_NOTICES
                                    : 1024U) ||
                    std::uint64_t{count} * stride > (stage ? 65536U : 262144U))
                    return callback_trap("Invalid continuation record range");
                length = static_cast<std::uint32_t>(
                    count * stride + (operation == Operation::ContinuationStageRecordsV3 ||
                                                 operation == Operation::ContinuationStageRecordsV4
                                             ? sizeof(HyprimateContinuationBatchV3)
                                         : operation == Operation::ContinuationStageRecordsV2
                                             ? sizeof(HyprimateContinuationBatchV2)
                                             : 0));
            } else {
                slot = static_cast<std::uint32_t>(args[0].of.i32);
                if (parameterBatch) {
                    const auto count = static_cast<std::uint32_t>(args[2].of.i32);
                    if (std::uint64_t{count} * PARAMETER_BYTES > UINT32_MAX ||
                        (count && count - 1 > UINT32_MAX - slot))
                        return callback_trap("Invalid parameter batch range");
                    length = static_cast<std::uint32_t>(count * PARAMETER_BYTES);
                } else
                    length = upload ? static_cast<std::uint32_t>(args[2].of.i32)
                                    : static_cast<std::uint32_t>(
                                          operation == Operation::OutputInfo ? OUTPUT_INFO_BYTES
                                          : operation == Operation::ContinuationPublicationResult
                                              ? sizeof(HyprimateContinuationPublicationV2)
                                          : operation == Operation::ContinuationPublicationResultV4
                                              ? sizeof(HyprimateContinuationPublicationV2)
                                          : operation == Operation::ContinuationAcknowledgeV4
                                              ? sizeof(std::uint64_t)
                                          : operation == Operation::ContinuationSourceToken
                                              ? sizeof(std::uint64_t)
                                          : operation == Operation::ContinuationRecordInfo
                                              ? sizeof(HyprimateContinuationRecordInfoV1)
                                              : PARAMETER_BYTES);
            }
            if (operation == Operation::ContinuationFrameResult) {
                if ((ptr & 7U) || ptr > memorySize ||
                    sizeof(HyprimateContinuationFrameResultV1) > memorySize - ptr || !base)
                    return callback_trap("Invalid continuation frame result");
                HyprimateContinuationFrameResultV1 header{};
                std::memcpy(&header, base + ptr, sizeof header);
                if (header.draw_count > state->continuation->max_draws || header.draw_count > 256)
                    return callback_trap("Continuation draw count exceeds declared limit");
                length = sizeof header + header.draw_count * sizeof(HyprimateContinuationDrawV1);
            }
            const bool windowRecord = (record && operation != Operation::Frame &&
                                          operation != Operation::ContinuationFrameResult) ||
                                      operation == Operation::ContinuationRecordInfo ||
                                      operation == Operation::ContinuationReadNotices ||
                                      operation == Operation::ContinuationPublicationResult ||
                                      operation == Operation::ContinuationSourceToken ||
                                      operation == Operation::ContinuationStageRecordsV2 ||
                                      operation == Operation::ContinuationStageRecordsV3 ||
                                      operation == Operation::ContinuationStageRecordsV4 ||
                                      operation == Operation::ContinuationPublicationResultV4 ||
                                      operation == Operation::ContinuationAcknowledgeV4;
            if ((ptr & (windowRecord ? 7U : 3U)) != 0 ||
                ((operation == Operation::Upload || (operation == Operation::WindowStageOutput &&
                                                        !worker_profile(state->import_profile))) &&
                    (length & 3U) != 0) ||
                (operation == Operation::WindowStageOutput && length == 0 && ptr != 0) ||
                (operation == Operation::UploadIndices && (length & 1U) != 0) ||
                static_cast<std::size_t>(ptr) > memorySize ||
                static_cast<std::size_t>(length) > memorySize - ptr ||
                (length != 0 && base == nullptr))
                return callback_trap("Host callback memory range is invalid");
            if (state->transferred > TRANSFER_BYTES_PER_TICK ||
                length > TRANSFER_BYTES_PER_TICK - state->transferred)
                return callback_trap("Host transfer budget exceeded");
            state->transferred += length;

            try {
                auto *data = length == 0 ? base : base + ptr;
                const auto span = std::span<std::byte>(reinterpret_cast<std::byte *>(data), length);
                std::int32_t result = 0;
                if (parameterBatch) {
                    for (std::size_t i = 0; i < length / PARAMETER_BYTES; ++i) {
                        const auto value = span.subspan(i * PARAMETER_BYTES, PARAMETER_BYTES);
                        result = state->window_host
                                     ? state->window_host(state->host_context,
                                           operation,
                                           slot + static_cast<std::uint32_t>(i),
                                           ptr + static_cast<std::uint32_t>(i * PARAMETER_BYTES),
                                           value)
                                     : state->host(state->host_context,
                                           operation,
                                           slot + static_cast<std::uint32_t>(i),
                                           value);
                        if (result != 0) break;
                    }
                } else {
                    result =
                        state->window_host
                            ? state->window_host(state->host_context, operation, slot, ptr, span)
                            : state->host(state->host_context, operation, slot, span);
                }
                if (result == 0 && operation == Operation::WindowStageOutput)
                    state->staged[state->staged_count++] = {ptr, length};
                if (result != 0 && !((operation == Operation::WorkerReadHandoff ||
                                         operation == Operation::WindowOutputLayout ||
                                         operation == Operation::ContinuationStageRecordsV2 ||
                                         operation == Operation::ContinuationStageRecordsV3 ||
                                         operation == Operation::ContinuationStageRecordsV4 ||
                                         operation == Operation::ContinuationAcknowledgeV4) &&
                                       result == 1))
                    return callback_trap("Host operation failed");
                results[0].kind = WASMTIME_I32;
                results[0].of.i32 = result;
            } catch (...) {
                return callback_trap("Host callback threw an exception");
            }
            return nullptr;
        }

        wasm_functype_t *make_host_type(std::size_t count, wasm_valkind_t kind, bool no_result) {
            std::array<wasm_valtype_t *, 4> values{};
            for (std::size_t i = 0; i < count; ++i) {
                values[i] = wasm_valtype_new(kind);
                if (!values[i]) {
                    for (std::size_t j = 0; j < i; ++j) wasm_valtype_delete(values[j]);
                    return nullptr;
                }
            }
            // NOLINTNEXTLINE(misc-const-correctness): C API writes through pointer
            wasm_valtype_t *result = nullptr;
            if (!no_result) result = wasm_valtype_new(kind);
            if (!no_result && !result) {
                for (std::size_t i = 0; i < count; ++i) wasm_valtype_delete(values[i]);
                return nullptr;
            }
            wasm_valtype_vec_t params;
            wasm_valtype_vec_t results;
            wasm_valtype_vec_new(&params, count, values.data());
            wasm_valtype_vec_new(&results, no_result ? 0 : 1, no_result ? nullptr : &result);
            return wasm_functype_new(&params, &results);
        }

        struct LinkerDelete {
            void operator()(wasmtime_linker_t *p) const noexcept {
                if (p) wasmtime_linker_delete(p);
            }
        };
    }  // namespace

    struct Module::Impl {
        wasmtime_module_t *module{};
        std::vector<std::string> exports;
        ImportProfile profile{ImportProfile::Legacy};
        bool continuations{};
        std::optional<std::uint64_t> declared_max_memory_bytes;
        Reservation reservation;
        ~Impl() {
            if (module) wasmtime_module_delete(module);
        }
    };

    struct Instance::Impl {
        InstanceState state;
        StoreReservation reservation;
        std::array<CallbackBinding, IMPORT_SPECS.size()> bindings{};
#ifdef WASMTIME_FEATURE_ASYNC
        wasmtime_call_future_t *future{};
        wasmtime_val_t fiber_result{};
        wasm_trap_t *fiber_trap{};
        wasmtime_error_t *fiber_error{};
        std::thread::id fiber_thread{};
#endif
        std::unique_ptr<WorkerInvocation> worker;
        std::uint64_t fiber_budget{};
        bool fiber_budget_started{}, fiber_faulted{}, fiber_cancelled{};
        bool initialized{};
        Impl() {
            for (std::size_t i = 0; i < bindings.size(); ++i)
                bindings[i] = {&state, &IMPORT_SPECS[i]};
        }
        ~Impl() {
#ifdef WASMTIME_FEATURE_ASYNC
            if (future) {
                if (fiber_thread != std::this_thread::get_id()) std::terminate();
                wasmtime_call_future_delete(future);
            }
            if (fiber_trap) wasm_trap_delete(fiber_trap);
            if (fiber_error) wasmtime_error_delete(fiber_error);
#endif
            if (state.store) wasmtime_store_delete(state.store);
        }
    };

    Module::Module() : m_impl(std::make_unique<Impl>()) {
    }
    Module::~Module() = default;

    std::optional<std::uint64_t> Module::declared_max_memory_bytes() const noexcept {
        return m_impl ? m_impl->declared_max_memory_bytes : std::nullopt;
    }

    StoreReservation::~StoreReservation() {
        if (!m_held) return;
        reservations().instances.fetch_sub(1, std::memory_order_relaxed);
    }
    StoreReservation::StoreReservation(StoreReservation &&other) noexcept
        : m_held(std::exchange(other.m_held, false)) {
    }
    StoreReservation &StoreReservation::operator=(StoreReservation &&other) noexcept {
        if (this != &other) {
            if (m_held) reservations().instances.fetch_sub(1, std::memory_order_relaxed);
            m_held = std::exchange(other.m_held, false);
        }
        return *this;
    }
    StoreReservation StoreReservation::try_acquire() {
        StoreReservation result;
        auto &count = reservations().instances;
        auto current = count.load(std::memory_order_relaxed);
        while (current < MAX_INSTANCES) {
            if (count.compare_exchange_weak(
                    current, current + 1, std::memory_order_relaxed, std::memory_order_relaxed)) {
                result.m_held = true;
                break;
            }
        }
        return result;
    }

    std::expected<void, std::string> Module::prepare(std::span<const std::byte> bytes,
        std::span<const std::string_view> exports,
        ImportProfile profile,
        bool continuations) {
        if (!m_impl) return std::unexpected("Module state is unavailable");
        if (bytes.empty() || bytes.size() > MAX_MODULE_BYTES)
            return std::unexpected("Module size must be between 1 byte and 512 KiB");
        if (exports.empty()) return std::unexpected("At least one entry-point export is required");
        if (profile != ImportProfile::Legacy && !lifecycle_profile(profile) &&
            !worker_profile(profile)
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            && profile != ImportProfile::PaperOpenFiberProbe
#endif
        )
            return std::unexpected("Unknown WebAssembly import profile");
        if (continuations && !lifecycle_profile(profile) && !worker_v3_profile(profile))
            return std::unexpected("Continuations require a window lifecycle or v3 worker profile");
        if (worker_profile(profile) && !continuations && exports.size() != 1)
            return std::unexpected("Worker modules require exactly one entry point");
#ifndef WASMTIME_FEATURE_ASYNC
        // Worker quanta require async yields; no supported non-async v51 SDK is
        // known locally, so this branch is inactive on supported routes. Legacy
        // and lifecycle synchronous profiles remain available without async.
        if (worker_profile(profile)
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            || profile == ImportProfile::PaperOpenFiberProbe
#endif
        )
            return std::unexpected("Worker profiles require Wasmtime async support");
#endif
        const auto scanError = detail::scan_module(bytes);
        if (!scanError.empty()) return std::unexpected(std::string(scanError));
        if (m_impl->module) return std::unexpected("Module is already prepared");
        Reservation reservation(true);
        if (!reservation) return std::unexpected("Live module limit (16) reached");
        const auto &runtime = engine_for(profile);
        if (!runtime.value) return std::unexpected(runtime.error);
        struct ModuleDelete {
            void operator()(wasmtime_module_t *p) const noexcept {
                if (p) wasmtime_module_delete(p);
            }
        };
        try {
            wasmtime_module_t *raw{};
            wasmtime_error_t *error{};
            {
                const std::lock_guard lock(compiler_mutex());
                error = wasmtime_module_new(runtime.value,
                    reinterpret_cast<const std::uint8_t *>(bytes.data()),
                    bytes.size(),
                    &raw);
            }
            if (error) return std::unexpected(error_message(error));
            std::unique_ptr<wasmtime_module_t, ModuleDelete> compiled(raw);
            std::optional<std::uint64_t> declared_max_memory_bytes;
            auto validation = validate_module(
                compiled.get(), exports, profile, continuations, declared_max_memory_bytes);
            if (!validation) return validation;
            std::vector<std::string> saved;
            saved.reserve(exports.size());
            for (const auto name : exports) saved.emplace_back(name);
            m_impl->exports = std::move(saved);
            m_impl->profile = profile;
            m_impl->continuations = continuations;
            m_impl->declared_max_memory_bytes = declared_max_memory_bytes;
            m_impl->module = compiled.release();
            m_impl->reservation = std::move(reservation);
            return {};
        } catch (const std::exception &error) {
            return std::unexpected(error.what());
        } catch (...) {
            return std::unexpected("Module preparation failed");
        }
    }

    Instance::Instance() : m_impl(std::make_unique<Impl>()) {
    }
    Instance::~Instance() = default;

    std::expected<void, std::string> Instance::initialize(const Module &module) {
        auto reservation = StoreReservation::try_acquire();
        if (!reservation) return std::unexpected("Live instance limit (16) reached");
        if (module.m_impl && worker_profile(module.m_impl->profile))
            return std::unexpected("Worker instances require a pre-acquired reservation");
        return initialize_reserved(module, reservation);
    }
    std::expected<void, std::string> Instance::initialize_continuation(const Module &module) {
        if (!module.m_impl || !module.m_impl->continuations)
            return std::unexpected("Module does not declare continuations");
        auto reservation = StoreReservation::try_acquire();
        if (!reservation) return std::unexpected("Live instance limit (16) reached");
        return initialize_reserved(module, reservation, true);
    }

    std::expected<void, std::string> Instance::initialize_worker(
        const Module &module, StoreReservation &&reservation) {
        if (!module.m_impl || !worker_profile(module.m_impl->profile))
            return std::unexpected("Module does not have the worker import profile");
        return initialize_reserved(module, reservation);
    }

    std::expected<void, std::string> Instance::initialize_reserved(
        const Module &module, StoreReservation &reservation, bool consumer_store) {
        if (!m_impl || m_impl->initialized)
            return std::unexpected("Instance is unavailable or already initialized");
        if (!module.m_impl || !module.m_impl->module)
            return std::unexpected("Module is not prepared");
        if (!reservation) return std::unexpected("A live instance reservation is required");
        const auto &runtime = engine_for(module.m_impl->profile);
        if (!runtime.value) return std::unexpected(runtime.error);
        struct StoreDelete {
            void operator()(wasmtime_store_t *p) const noexcept {
                if (p) wasmtime_store_delete(p);
            }
        };
        try {
            std::unique_ptr<wasmtime_store_t, StoreDelete> store(
                wasmtime_store_new(runtime.value, nullptr, nullptr));
            if (!store) return std::unexpected("Wasmtime store allocation failed");
            wasmtime_store_limiter(
                store.get(), static_cast<std::int64_t>(MEMORY_BYTES), MAX_TABLE_ELEMENTS, 1, 1, 1);
            auto *context = wasmtime_store_context(store.get());
            wasmtime_linker_t *linker_raw = wasmtime_linker_new(runtime.value);
            if (!linker_raw) return std::unexpected("Wasmtime linker allocation failed");
            const std::unique_ptr<wasmtime_linker_t, LinkerDelete> linker(linker_raw);

            for (std::size_t i = 0; i < IMPORT_SPECS.size(); ++i) {
                const auto &spec = IMPORT_SPECS[i];
                if (!allowed(spec, module.m_impl->profile, module.m_impl->continuations)) continue;
                wasm_functype_t *type =
                    make_host_type(spec.arity, spec.kind(), spec.math == MathOperation::Batch);
                if (!type) return std::unexpected("Host function type allocation failed");
                // A dual-phase binary still needs its producer imports to link.
                const bool deny = consumer_store && !consumer_import(spec);
                const auto callback =
                    deny ? producer_import_on_consumer
                         : (spec.math == MathOperation::None ? host_callback : math_callback);
                wasmtime_error_t *error = wasmtime_linker_define_func(linker.get(),
                    spec.module.data(),
                    spec.module.size(),
                    spec.name.data(),
                    spec.name.size(),
                    type,
                    callback,
                    deny ? nullptr : &m_impl->bindings[i],
                    nullptr);
                wasm_functype_delete(type);
                if (error) return std::unexpected(error_message(error));
            }

            wasmtime_instance_t instance{};
            wasm_trap_t *trap{};
            wasmtime_error_t *error{};
#ifdef WASMTIME_FEATURE_ASYNC
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
            if (module.m_impl->profile == ImportProfile::PaperOpenFiberProbe) {
                auto *future = wasmtime_linker_instantiate_async(
                    linker.get(), context, module.m_impl->module, &instance, &trap, &error);
                if (!future) return std::unexpected("Wasmtime async instantiation failed");
                const bool completed = wasmtime_call_future_poll(future);
                wasmtime_call_future_delete(future);
                if (!completed) {
                    if (error) wasmtime_error_delete(error);
                    if (trap) wasm_trap_delete(trap);
                    return std::unexpected("Unexpected yield during instantiation");
                }
            } else
#endif
#endif
                error = wasmtime_linker_instantiate(
                    linker.get(), context, module.m_impl->module, &instance, &trap);
            if (error) return std::unexpected(error_message(error));
            if (trap) return std::unexpected(trap_message(trap));
            wasmtime_extern_t memory_export{};
            if (!wasmtime_instance_export_get(context, &instance, "memory", 6, &memory_export))
                return std::unexpected(
                    "Instantiated module did not provide its required memory export");
            if (memory_export.kind != WASMTIME_EXTERN_MEMORY) {
                wasmtime_extern_delete(&memory_export);
                return std::unexpected("Instantiated module memory export has an invalid kind");
            }
            m_impl->state.memory = memory_export.of.memory;
            wasmtime_extern_delete(&memory_export);

            std::vector<wasmtime_func_t> functions;
            functions.reserve(module.m_impl->exports.size());
            for (const auto &name : module.m_impl->exports) {
                wasmtime_extern_t item{};
                if (!wasmtime_instance_export_get(
                        context, &instance, name.data(), name.size(), &item))
                    return std::unexpected("Required entry-point export could not be resolved");
                if (item.kind != WASMTIME_EXTERN_FUNC) {
                    wasmtime_extern_delete(&item);
                    return std::unexpected("Required entry-point export has an invalid kind");
                }
                functions.push_back(item.of.func);
                wasmtime_extern_delete(&item);
            }
            m_impl->state.store = store.release();
            m_impl->state.context = context;
            m_impl->state.instance = instance;
            m_impl->state.import_profile = module.m_impl->profile;
            m_impl->state.continuation_enabled = module.m_impl->continuations;
            m_impl->state.consumer_store = consumer_store;
            m_impl->state.functions = std::move(functions);
            m_impl->reservation = std::move(reservation);
            m_impl->initialized = true;
            return {};
        } catch (const std::exception &error) {
            return std::unexpected(error.what());
        } catch (...) {
            return std::unexpected("Instance initialization failed");
        }
    }

#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
    std::expected<void, std::string> Instance::begin_paper_fiber_budget(
        std::uint64_t total_fuel, std::uint64_t yield_interval) {
        if (!m_impl || !m_impl->initialized ||
            m_impl->state.import_profile != ImportProfile::PaperOpenFiberProbe)
            return std::unexpected("Instance is not a Paper fiber probe");
        const auto &state = m_impl->state;
        if (state.busy || m_impl->fiber_budget_started || m_impl->fiber_faulted || !total_fuel)
            return std::unexpected("Paper fiber budget is unavailable");
#ifdef WASMTIME_FEATURE_ASYNC
        if (auto *error = wasmtime_context_fuel_async_yield_interval(state.context, yield_interval))
            return std::unexpected(error_message(error));
        if (auto *error = wasmtime_context_set_fuel(state.context, total_fuel))
            return std::unexpected(error_message(error));
        m_impl->fiber_budget = total_fuel;
        m_impl->fiber_budget_started = true;
        return {};
#else
        (void)yield_interval;
        return std::unexpected("Wasmtime async support is unavailable");
#endif
    }

    std::expected<void, std::string> Instance::start_paper_fiber(
        std::size_t export_index, WindowHost host, void *context) {
        if (!m_impl || !m_impl->initialized ||
            m_impl->state.import_profile != ImportProfile::PaperOpenFiberProbe)
            return std::unexpected("Instance is not a Paper fiber probe");
        auto &state = m_impl->state;
        if (state.busy || !m_impl->fiber_budget_started || m_impl->fiber_faulted)
            return std::unexpected("Paper fiber Store is unavailable");
        if (!host || export_index >= state.functions.size())
            return std::unexpected("Invalid Paper fiber invocation");
#ifdef WASMTIME_FEATURE_ASYNC
        state.readable = false;
        state.staged_count = 0;
        state.calls = state.transferred = 0;
        state.math_calls = 0;
        state.math_host_calls = 0;
        state.window_host = host;
        state.host_context = context;
        state.tick_active = state.busy = true;
        m_impl->fiber_result = {};
        m_impl->fiber_trap = nullptr;
        m_impl->fiber_error = nullptr;
        m_impl->fiber_thread = std::this_thread::get_id();
        m_impl->future = wasmtime_func_call_async(state.context,
            &state.functions[export_index],
            nullptr,
            0,
            &m_impl->fiber_result,
            1,
            &m_impl->fiber_trap,
            &m_impl->fiber_error);
        if (!m_impl->future) {
            state.busy = state.tick_active = false;
            state.window_host = nullptr;
            state.host_context = nullptr;
            m_impl->fiber_faulted = true;
            return std::unexpected("Wasmtime async call allocation failed");
        }
        return {};
#else
        (void)context;
        return std::unexpected("Wasmtime async support is unavailable");
#endif
    }

    std::expected<Instance::FiberPoll, std::string> Instance::poll_paper_fiber() {
#ifdef WASMTIME_FEATURE_ASYNC
        if (!m_impl || !m_impl->future) return std::unexpected("No Paper fiber is in flight");
        if (m_impl->fiber_thread != std::this_thread::get_id())
            return std::unexpected("Paper fiber must be polled on its starting thread");
        if (!wasmtime_call_future_poll(m_impl->future)) return FiberPoll::Pending;
        wasmtime_call_future_delete(m_impl->future);
        m_impl->future = nullptr;
        auto &state = m_impl->state;
        state.busy = state.tick_active = false;
        state.window_host = nullptr;
        state.host_context = nullptr;
        if (m_impl->fiber_error) {
            m_impl->fiber_faulted = true;
            return std::unexpected(error_message(std::exchange(m_impl->fiber_error, nullptr)));
        }
        if (m_impl->fiber_trap) {
            wasmtime_trap_code_t code{};
            const bool exhausted = wasmtime_trap_code(m_impl->fiber_trap, &code) &&
                                   code == WASMTIME_TRAP_CODE_OUT_OF_FUEL;
            m_impl->fiber_faulted = true;
            auto *trap = std::exchange(m_impl->fiber_trap, nullptr);
            if (exhausted) {
                wasm_trap_delete(trap);
                return FiberPoll::FuelExhausted;
            }
            return std::unexpected(trap_message(trap));
        }
        const auto kind = m_impl->fiber_result.kind;
        const auto status = kind == WASMTIME_I32 ? m_impl->fiber_result.of.i32 : 0;
        wasmtime_val_unroot(&m_impl->fiber_result);
        std::uint64_t remaining{};
        if (auto *error = wasmtime_context_get_fuel(state.context, &remaining)) {
            m_impl->fiber_faulted = true;
            return std::unexpected(error_message(error));
        }
        if (!remaining) {
            m_impl->fiber_faulted = true;
            return FiberPoll::FuelExhausted;
        }
        if (kind != WASMTIME_I32 || status != 0) {
            m_impl->fiber_faulted = true;
            return std::unexpected("Paper fiber entry point failed");
        }
        state.readable = true;
        return FiberPoll::Returned;
#else
        return std::unexpected("Wasmtime async support is unavailable");
#endif
    }

    std::expected<void, std::string> Instance::cancel_paper_fiber() {
#ifdef WASMTIME_FEATURE_ASYNC
        if (!m_impl || !m_impl->future) return std::unexpected("No Paper fiber is in flight");
        if (m_impl->fiber_thread != std::this_thread::get_id())
            return std::unexpected("Paper fiber must be cancelled on its starting thread");
        wasmtime_call_future_delete(m_impl->future);
        m_impl->future = nullptr;
        m_impl->fiber_cancelled = true;
        m_impl->fiber_faulted = true;
        auto &state = m_impl->state;
        state.busy = state.tick_active = state.readable = false;
        state.staged_count = 0;
        state.window_host = nullptr;
        state.host_context = nullptr;
        return {};
#else
        return std::unexpected("Wasmtime async support is unavailable");
#endif
    }

    std::expected<std::uint64_t, std::string> Instance::paper_fuel_consumed() const {
        if (!m_impl || !m_impl->initialized || !m_impl->fiber_budget_started ||
            m_impl->fiber_cancelled || m_impl->state.busy)
            return std::unexpected("Paper fuel is unavailable");
        std::uint64_t remaining{};
        if (auto *error = wasmtime_context_get_fuel(m_impl->state.context, &remaining))
            return std::unexpected(error_message(error));
        if (remaining > m_impl->fiber_budget) return std::unexpected("Invalid Paper fuel balance");
        return m_impl->fiber_budget - remaining;
    }
#endif

    std::expected<void, std::string> Instance::begin_tick(std::uint64_t fuel) {
        if (!m_impl || !m_impl->initialized) return std::unexpected("Instance is not initialized");
        if (worker_profile(m_impl->state.import_profile) && !m_impl->state.consumer_store)
            return std::unexpected("Worker ticks are managed by run_worker");
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
        if (m_impl->state.import_profile == ImportProfile::PaperOpenFiberProbe)
            return std::unexpected("Paper probe ticks are managed by its fiber budget");
#endif
        if (m_impl->state.busy) return std::unexpected("Instance Store is already in use");
        if (!fuel || fuel > MAX_WORKER_FUEL_PER_QUANTUM)
            return std::unexpected("Invalid lifecycle fuel quantum");
        m_impl->state.readable = false;
        m_impl->state.staged_count = 0;
        wasmtime_error_t *error = wasmtime_context_set_fuel(m_impl->state.context, fuel);
        if (error) return std::unexpected(error_message(error));
        m_impl->state.calls = 0;
        m_impl->state.math_calls = 0;
        m_impl->state.math_host_calls = 0;
        m_impl->state.transferred = 0;
        m_impl->state.host = nullptr;
        m_impl->state.window_host = nullptr;
        m_impl->state.host_context = nullptr;
        m_impl->state.tick_active = true;
        return {};
    }

    namespace {
        std::expected<void, std::string> invoke(InstanceState &state,
            std::size_t export_index,
            Host host,
            WindowHost window_host,
            void *context,
            ExecutionStatistics *profile,
            bool worker = false) {
            if (state.busy) return std::unexpected("Instance Store is already in use");
            if (!state.tick_active)
                return std::unexpected("begin_tick must be called before running an export");
            if ((!host && !window_host) || (host && window_host))
                return std::unexpected("Host callback must not be null");
            if (export_index >= state.functions.size())
                return std::unexpected("Export index is out of range");
            const bool windowProfile =
                lifecycle_profile(state.import_profile) || state.consumer_store;
            if (worker_profile(state.import_profile) && !state.consumer_store
                    ? (!worker || !window_host || host)
                    : (worker || ((window_host != nullptr) != windowProfile)))
                return std::unexpected("Host callback does not match the module import profile");
            state.readable = false;
            state.staged_count = 0;
            state.busy = true;
            const auto callsBefore = profile ? state.calls : 0;
            const auto mathCallsBefore = profile ? state.math_calls : 0;
            const auto mathHostCallsBefore = profile ? state.math_host_calls : 0;
            const auto transferredBefore = profile ? state.transferred : 0;
            state.host = host;
            state.window_host = window_host;
            state.host_context = context;
            state.host_ns = profile ? &profile->host_ns : nullptr;
            const hyprimate::ScopeExit clearRunState{[&] noexcept {
                state.host = nullptr;
                state.window_host = nullptr;
                state.host_context = nullptr;
                state.host_ns = nullptr;
                state.busy = false;
            }};
            wasmtime_val_t result{};
            wasm_trap_t *trap{};
            const auto start = profile ? SteadyClock::now() : SteadyClock::time_point{};
            wasmtime_error_t *error = wasmtime_func_call(
                state.context, &state.functions[export_index], nullptr, 0, &result, 1, &trap);
            if (profile) {
                profile->entry_calls += 1;
                profile->host_calls += static_cast<std::uint64_t>(state.calls - callsBefore);
                profile->math_calls +=
                    static_cast<std::uint64_t>(state.math_calls - mathCallsBefore);
                profile->math_host_calls +=
                    static_cast<std::uint64_t>(state.math_host_calls - mathHostCallsBefore);
                profile->transfer_bytes +=
                    static_cast<std::uint64_t>(state.transferred - transferredBefore);
                profile->inclusive_ns += elapsed_ns(start, SteadyClock::now());
            }
            if (error) return std::unexpected(error_message(error));
            if (trap) return std::unexpected(trap_message(trap));
            const auto kind = result.kind;
            const auto status = kind == WASMTIME_I32 ? result.of.i32 : 0;
            wasmtime_val_unroot(&result);
            if (kind != WASMTIME_I32)
                return std::unexpected("WebAssembly entry point did not return i32");
            if (status != 0)
                return std::unexpected(
                    "WebAssembly entry point returned status " + std::to_string(status));
            state.readable = window_host != nullptr;
            return {};
        }
    }  // namespace

    std::expected<void, std::string> Instance::run(
        std::size_t export_index, Host host, void *context, ExecutionStatistics *profile) {
        if (!m_impl || !m_impl->initialized) return std::unexpected("Instance is not initialized");
        return invoke(m_impl->state, export_index, host, nullptr, context, profile);
    }

    std::expected<void, std::string> Instance::run_window(
        std::size_t export_index, WindowHost host, void *context, ExecutionStatistics *profile) {
        if (!m_impl || !m_impl->initialized) return std::unexpected("Instance is not initialized");
        return invoke(m_impl->state, export_index, nullptr, host, context, profile);
    }

    std::expected<void, std::string> Instance::run_continuation(std::size_t export_index,
        WindowHost host,
        void *context,
        const ContinuationInvocation &invocation,
        ExecutionStatistics *profile) {
        if (!m_impl || !m_impl->initialized || !m_impl->state.continuation_enabled)
            return std::unexpected("Continuation capability is not enabled");
        auto &state = m_impl->state;
        if (state.busy || state.continuation ||
            (!lifecycle_profile(state.import_profile) && !state.consumer_store) ||
            (state.consumer_store != (invocation.phase == ContinuationPhase::ConsumerUpdate)) ||
            invocation.strides.empty() || invocation.strides.size() > 8 ||
            (invocation.phase != ContinuationPhase::ProducerProject &&
                invocation.phase != ContinuationPhase::ProducerObserve &&
                invocation.phase != ContinuationPhase::ConsumerUpdate) ||
            (invocation.phase == ContinuationPhase::ConsumerUpdate &&
                (invocation.strides.size() != 1 || !invocation.max_draws ||
                    invocation.max_draws > 256)) ||
            std::ranges::any_of(invocation.strides,
                [](auto stride) { return !stride || stride > 256 || stride % 4; }))
            return std::unexpected("Invalid continuation invocation");
        state.continuation = &invocation;
        const hyprimate::ScopeExit reset{[&] noexcept { state.continuation = nullptr; }};
        return invoke(state, export_index, nullptr, host, context, profile);
    }

    namespace {
        bool worker_box(const double (&box)[4], bool positive = false) noexcept {
            for (const auto v : box)
                if (!std::isfinite(v)) return false;
            return !positive || (box[2] > 0 && box[3] > 0 && std::isfinite(box[0] + box[2]) &&
                                    std::isfinite(box[1] + box[3]));
        }
        bool worker_zero_box(const double (&box)[4]) noexcept {
            for (const auto v : box)
                if (v != 0) return false;
            return true;
        }
        bool worker_observation_ok(
            const HyprimateWindowObservationV1 &v, bool resize, bool v3) noexcept {
            const bool open = !resize && v.event == HyprimateOpen;
            const bool close = v3 && v.event == HyprimateClose;
            const bool resizeJob = resize || (v3 && v.event == HyprimateResize);
            if (close && !(v.flags & HyprimateWindowDying)) return false;
            if (!v.tick ||
                (!close && !open && v.event != (resize ? HyprimateResize : HyprimateMove) &&
                    !(v3 && v.event == HyprimateResize)) ||
                (v.previous_event != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT &&
                    v.previous_event > HyprimateResize) ||
                v.phase != HyprimateWindowProject || v.reserved || (v.flags & ~0x1fffU) ||
                (v.motion_flags & ~0xffU) || v.edge > HyprimateWindowEdgeRight ||
                v.opening_edge > HyprimateWindowEdgeRight || v.delta_s != 0 ||
                !std::isfinite(v.event_elapsed_s) || v.event_elapsed_s < 0 ||
                !std::isfinite(v.sample_s) || !std::isfinite(v.requested_duration_s) ||
                !std::isfinite(v.scale) || v.scale <= 0 ||
                (v.flags &
                    (HyprimateWindowWorkspaceBypass |
                        (close ? 0U : static_cast<unsigned>(HyprimateWindowDying)) |
                        (resizeJob || close ? 0U
                                            : static_cast<unsigned>(HyprimateWindowResizeHeld)))) ||
                !worker_box(v.body, true) || !worker_box(v.capture, true) ||
                !worker_box(v.goal_body, true) || !worker_box(v.rest_capture, true) ||
                !worker_box(v.screen, true) || !worker_box(v.work_area, true) ||
                !worker_box(v.motion_from_body) || !worker_box(v.motion_from_capture) ||
                !worker_box(v.motion_body) || !worker_box(v.motion_capture) ||
                !worker_box(v.presented_body) || !worker_box(v.previous_presented_body))
                return false;
            for (const double x : v.pointer)
                if (!std::isfinite(x)) return false;
            for (const double x : v.edge_frame)
                if (!std::isfinite(x)) return false;
            if (!(v.flags & HyprimateWindowPointerValid) &&
                (v.pointer[0] != 0 || v.pointer[1] != 0))
                return false;
            if (v.edge == HyprimateWindowEdgeNone)
                for (const double x : v.edge_frame)
                    if (x != 0) return false;
            if (!(v.motion_flags & HyprimateWindowMotionSample) &&
                ((v.motion_flags & (HyprimateWindowTranslated | HyprimateWindowResized |
                                       HyprimateWindowCaptureChanged)) ||
                    !worker_zero_box(v.motion_from_body) ||
                    !worker_zero_box(v.motion_from_capture) || !worker_zero_box(v.motion_body) ||
                    !worker_zero_box(v.motion_capture)))
                return false;
            if (open && (!(v.flags & HyprimateWindowOpenEnabled) ||
                            v.previous_event != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT ||
                            (v.flags & (HyprimateWindowRetainedEventEntry |
                                           HyprimateWindowWorkspaceMoving)) ||
                            (v.motion_flags & HyprimateWindowWorkspaceShifted) ||
                            !std::ranges::equal(v.body, v.goal_body) ||
                            !std::ranges::equal(v.capture, v.rest_capture)))
                return false;
            if (resizeJob && ((v.previous_event != HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT &&
                                  v.previous_event != HyprimateResize &&
                                  !(v3 && v.previous_event == HyprimateMove)) ||
                                 (v.flags & (HyprimateWindowRetainedEventEntry |
                                                HyprimateWindowWorkspaceMoving)) ||
                                 (v.motion_flags & HyprimateWindowWorkspaceShifted) ||
                                 (resize && v.scale != 1) ||
                                 ((v.motion_flags & HyprimateWindowMotionSample) &&
                                     (!worker_box(v.motion_from_body, true) ||
                                         !worker_box(v.motion_from_capture, true) ||
                                         !worker_box(v.motion_body, true) ||
                                         !worker_box(v.motion_capture, true)))))
                return false;
            return (v.motion_flags & HyprimateWindowPresentedGeometry) ||
                   (worker_zero_box(v.presented_body) &&
                       worker_zero_box(v.previous_presented_body));
        }
        bool worker_pose_ok(const HyprimateWindowPoseResultV1 &pose) noexcept {
            if ((pose.flags & ~HyprimateWindowClipPresent) || !worker_box(pose.bounds, true) ||
                !worker_box(pose.clip) || !std::isfinite(pose.progress))
                return false;
            if (!(pose.flags & HyprimateWindowClipPresent)) return worker_zero_box(pose.clip);
            return worker_box(pose.clip, true) && pose.clip[0] >= pose.bounds[0] &&
                   pose.clip[1] >= pose.bounds[1] &&
                   pose.clip[0] + pose.clip[2] <= pose.bounds[0] + pose.bounds[2] &&
                   pose.clip[1] + pose.clip[3] <= pose.bounds[1] + pose.bounds[3];
        }
        std::int32_t worker_callback(void *opaque,
            Operation op,
            std::uint32_t slot,
            std::uint32_t offset,
            std::span<std::byte> data) {
            auto &call = *static_cast<WorkerCall *>(opaque);
            if (op == Operation::WorkerJob) {
                if (call.read_job) return -1;
                std::memcpy(data.data(), &call.job, sizeof call.job);
                call.read_job = true;
                return 0;
            }
            if (op == Operation::ContinuationCanStage)
                return call.read_job && call.exchange && call.exchange->publish_eligible &&
                               slot < call.exchange->continuation_specs.size() &&
                               call.exchange->source.token &&
                               (call.exchange->source.declarations & (1U << slot)) &&
                               (slot >= call.exchange->publication_receipts.size() ||
                                   !call.exchange->publication_receipts[slot] ||
                                   call.exchange->publication_receipts[slot]->ready())
                           ? 1
                           : 0;
            if (!call.read_job) return -1;
            switch (op) {
                case Operation::ContinuationSourceToken: {
                    const auto source = call.exchange && call.exchange->publish_eligible &&
                                                slot < call.exchange->continuation_specs.size() &&
                                                (call.exchange->source.declarations & (1U << slot))
                                            ? call.exchange->source.token
                                            : 0;
                    std::memcpy(data.data(), &source, sizeof source);
                    return 0;
                }
                case Operation::ContinuationPublicationResult:
                case Operation::ContinuationPublicationResultV4: {
                    if (!call.exchange || slot >= call.exchange->publication_receipts.size() ||
                        !call.exchange->publication_receipts[slot])
                        return -1;
                    const auto snapshot =
                        op == Operation::ContinuationPublicationResultV4
                            ? call.exchange->publication_receipts[slot]->fifo_snapshot()
                            : call.exchange->publication_receipts[slot]->snapshot();
                    const HyprimateContinuationPublicationV2 result{
                        snapshot.id, static_cast<std::uint32_t>(snapshot.result), 0};
                    std::memcpy(data.data(), &result, sizeof result);
                    return 0;
                }
                case Operation::ContinuationAcknowledgeV4: {
                    if (!call.exchange || slot >= call.exchange->publication_receipts.size() ||
                        !call.exchange->publication_receipts[slot])
                        return -1;
                    std::uint64_t id{};
                    std::memcpy(&id, data.data(), sizeof id);
                    return call.exchange->publication_receipts[slot]->acknowledge(id) ? 0 : 1;
                }
                case Operation::ContinuationStageRecords:
                case Operation::ContinuationStageRecordsV2:
                case Operation::ContinuationStageRecordsV3:
                case Operation::ContinuationStageRecordsV4: {
                    if (!call.exchange || slot >= call.exchange->continuation_specs.size() ||
                        slot >= call.exchange->continuation_buffers.size())
                        return -1;
                    if (!call.exchange->publish_eligible || call.continuations[slot].bytes)
                        return op == Operation::ContinuationStageRecordsV4 ? 1 : -1;
                    if (!call.exchange->source.token ||
                        !(call.exchange->source.declarations & (1U << slot)))
                        return op == Operation::ContinuationStageRecordsV3 ||
                                       op == Operation::ContinuationStageRecordsV4
                                   ? 1
                                   : -1;
                    std::uint64_t correlation = 0;
                    if (op == Operation::ContinuationStageRecordsV2 ||
                        op == Operation::ContinuationStageRecordsV3 ||
                        op == Operation::ContinuationStageRecordsV4) {
                        const auto header = op == Operation::ContinuationStageRecordsV2
                                                ? sizeof(HyprimateContinuationBatchV2)
                                                : sizeof(HyprimateContinuationBatchV3);
                        if (data.size() < header ||
                            slot >= call.exchange->publication_receipts.size() ||
                            !call.exchange->publication_receipts[slot])
                            return -1;
                        std::memcpy(&correlation, data.data(), sizeof correlation);
                        if (op == Operation::ContinuationStageRecordsV3 ||
                            op == Operation::ContinuationStageRecordsV4) {
                            std::uint64_t token{};
                            std::memcpy(&token, data.data() + sizeof correlation, sizeof token);
                            if (token != call.exchange->source.token) return 1;
                        }
                        data = data.subspan(header);
                    }
                    const auto &spec = call.exchange->continuation_specs[slot];
                    const auto buffer = call.exchange->continuation_buffers[slot];
                    if (!spec.stride || data.empty() || data.size() % spec.stride ||
                        data.size() / spec.stride > spec.records || data.size() > spec.bytes ||
                        data.size() > buffer.size())
                        return -1;
                    if (op == Operation::ContinuationStageRecordsV4) {
                        if (!call.exchange->publication_receipts[slot]->begin_fifo(correlation))
                            return 1;
                    } else if ((op == Operation::ContinuationStageRecordsV2 ||
                                   op == Operation::ContinuationStageRecordsV3) &&
                               !call.exchange->publication_receipts[slot]->begin(correlation))
                        return 1;
                    std::memcpy(buffer.data(), data.data(), data.size());
                    call.continuations[slot] = {static_cast<std::uint32_t>(data.size()),
                        static_cast<std::uint16_t>(data.size() / spec.stride),
                        correlation};
                    return 0;
                }
                case Operation::WorkerPublication: {
                    if (!call.exchange || call.read_publication) return -1;
                    // Explicit 24-byte base or 48-byte checkpoint publication layout: fill the
                    // pinned struct and copy the worker_publication_bytes prefix handed to data.
                    HyprimateWindowWorkerPublicationV3 publication{};
                    publication.publish_eligible = call.exchange->publish_eligible;
                    publication.open_to_close = call.exchange->open_to_close;
                    publication.last_drawn_serial = call.exchange->last_drawn_serial;
                    if (call.exchange->presentation_checkpoints) {
                        publication.confirmed_serial = call.exchange->confirmed_serial;
                        publication.rollback_serial = call.exchange->rollback_serial;
                        publication.retain_from_serial = call.exchange->retain_from_serial;
                    }
                    std::memcpy(data.data(), &publication, data.size());
                    call.read_publication = true;
                    return 0;
                }
                case Operation::WorkerSceneSerial:
                    if (!call.exchange) return -1;
                    std::memcpy(data.data(), &call.exchange->scene_serial, sizeof(std::uint64_t));
                    return 0;
                case Operation::WorkerObstacles:
                    if (!call.exchange || !call.exchange->obstacles) return -1;
                    std::memcpy(data.data(),
                        call.exchange->obstacles,
                        sizeof(HyprimateWindowWorkerObstaclesV3));
                    return 0;
                case Operation::WorkerStageHandoff:
                    if (!call.exchange || !call.exchange->handoff_bytes || call.wrote_handoff ||
                        data.size() != call.exchange->handoff_bytes ||
                        (!call.exchange->presentation_checkpoints &&
                            call.job.observation.event != HyprimateMove &&
                            call.job.observation.event != HyprimateResize))
                        return -1;
                    call.handoff = {offset, static_cast<std::uint32_t>(data.size())};
                    call.wrote_handoff = true;
                    return 0;
                case Operation::WorkerReadHandoff:
                    if (!call.exchange || !call.exchange->handoff_bytes || call.read_handoff ||
                        call.job.op != HyprimateWindowWorkerBegin ||
                        (call.job.observation.event != HyprimateClose &&
                            call.job.observation.event != HyprimateMove &&
                            call.job.observation.event != HyprimateResize) ||
                        data.size() != call.exchange->handoff_bytes)
                        return -1;
                    call.read_handoff = true;
                    if (call.exchange->handoff.empty()) return 1;
                    if (call.exchange->handoff.size() != data.size()) return -1;
                    std::memcpy(data.data(), call.exchange->handoff.data(), data.size());
                    return 0;
                case Operation::WorkerResult:
                    if (call.wrote_result) return -1;
                    std::memcpy(&call.result, data.data(), sizeof call.result);
                    call.wrote_result = true;
                    return call.result.reserved == 0 &&
                                   (call.result.status == HyprimateWindowWorkerPose ||
                                       call.result.status == HyprimateWindowWorkerComplete)
                               ? 0
                               : -1;
                case Operation::WindowPoseResult:
                    if (call.wrote_pose) return -1;
                    std::memcpy(&call.pose, data.data(), sizeof call.pose);
                    call.wrote_pose = true;
                    return worker_pose_ok(call.pose) ? 0 : -1;
                case Operation::WindowStageOutput:
                    if (slot >= call.specs.size() || (call.outputs & (1U << slot)) ||
                        data.size() > call.specs[slot].bytes ||
                        data.size() %
                            (call.specs[slot].format == WorkerOutputFormat::U16 ? 2U : 4U))
                        return -1;
                    call.ranges[slot] = {offset, static_cast<std::uint32_t>(data.size())};
                    call.outputs |= 1U << slot;
                    return 0;
                case Operation::Parameter:
                    if (slot >= call.parameters.size()) return -1;
                    std::memcpy(data.data(), &call.parameters[slot], sizeof(HyprimateParameterV1));
                    return 0;
                case Operation::OutputInfo: {
                    if (slot >= call.specs.size()) return -1;
                    const auto &spec = call.specs[slot];
                    const auto width = spec.format == WorkerOutputFormat::U16 ? 2U : 4U;
                    const HyprimateOutputV1 info =
                        spec.format == WorkerOutputFormat::F32
                            ? HyprimateOutputV1{HyprimateBuffer, spec.bytes, 0, 0, 0, 0}
                            : HyprimateOutputV1{HyprimateIndexStream,
                                  spec.bytes,
                                  spec.vertices,
                                  spec.bytes / width,
                                  0,
                                  width};
                    std::memcpy(data.data(), &info, sizeof info);
                    return 0;
                }
                default:
                    return -1;
            }
        }
    }  // namespace

    std::expected<WorkerStatus, std::string> Instance::run_worker(
        const HyprimateWindowWorkerJobV1 &job,
        std::span<const HyprimateParameterV1> parameters,
        std::span<const WorkerOutputSpec> output_specs,
        WorkerPacket &packet,
        std::span<std::byte> storage,
        ExecutionStatistics *profile,
        std::uint64_t fuel_per_quantum,
        const WorkerExchange *exchange) {
        packet = {};
        if (!m_impl || !m_impl->initialized || m_impl->state.consumer_store ||
            !worker_profile(m_impl->state.import_profile))
            return std::unexpected("Worker instance is not initialized");
        auto &state = m_impl->state;
#ifdef WASMTIME_FEATURE_ASYNC
        const bool resuming = m_impl->worker && m_impl->future;
#else
        const bool resuming = false;
#endif
        if (state.busy && !resuming) return std::unexpected("Instance Store is already in use");
        if (!resuming &&
            (state.worker_faulted ||
                (state.worker_complete &&
                    !(worker_v3_profile(state.import_profile) && exchange &&
                        exchange->open_to_close && state.worker_identity.event == HyprimateOpen &&
                        job.observation.event == HyprimateClose))))
            return std::unexpected("Worker is no longer runnable");
        const auto fault = [&](std::string message) -> std::expected<WorkerStatus, std::string> {
            if (m_impl->worker && m_impl->worker->call.exchange) {
                const auto &call = m_impl->worker->call;
                for (std::size_t i = 0;
                    i < call.continuations.size() && i < call.exchange->publication_receipts.size();
                    ++i)
                    if (call.continuations[i].correlation && call.exchange->publication_receipts[i])
                        call.exchange->publication_receipts[i]->finish(
                            call.continuations[i].correlation,
                            animation::PublicationResult::Rejected);
            }
#ifdef WASMTIME_FEATURE_ASYNC
            if (m_impl->future) {
                if (m_impl->fiber_thread != std::this_thread::get_id()) std::terminate();
                wasmtime_call_future_delete(m_impl->future);
                m_impl->future = nullptr;
            }
            if (m_impl->fiber_trap) {
                wasm_trap_delete(m_impl->fiber_trap);
                m_impl->fiber_trap = nullptr;
            }
            if (m_impl->fiber_error) {
                wasmtime_error_delete(m_impl->fiber_error);
                m_impl->fiber_error = nullptr;
            }
#endif
            state.busy = false;
            state.tick_active = false;
            state.readable = false;
            state.window_host = nullptr;
            state.host_context = nullptr;
            state.host_ns = nullptr;
            state.worker_publication_bytes = 0;
            state.continuation = nullptr;
            m_impl->worker.reset();
            state.worker_faulted = true;
            return std::unexpected(std::move(message));
        };
        const bool v3 = worker_v3_profile(state.import_profile);
        if (!resuming) {
            if (fuel_per_quantum == 0 || fuel_per_quantum > MAX_WORKER_FUEL_PER_QUANTUM)
                return fault("Invalid worker fuel quantum");
            const bool resize = state.import_profile == ImportProfile::WindowWorkerResizeV2;
            const bool resizeJob = resize || (v3 && job.observation.event == HyprimateResize);
            const bool transition = v3 && exchange && exchange->open_to_close &&
                                    state.worker_started &&
                                    state.worker_identity.event == HyprimateOpen &&
                                    job.observation.event == HyprimateClose &&
                                    (exchange->presentation_checkpoints ? exchange->rollback_serial
                                                                        : exchange->scene_serial) &&
                                    job.advance_s == 0;
            if ((v3 && (!exchange || exchange->handoff_bytes > WORKER_MAX_HANDOFF_BYTES ||
                           (exchange->open_to_close && !transition) ||
                           (!exchange->handoff.empty() &&
                               exchange->handoff.size() != exchange->handoff_bytes))) ||
                job.reserved || !job.serial || job.serial <= state.worker_serial ||
                !std::isfinite(job.advance_s) || job.advance_s < 0 || job.advance_s > 0.05 ||
                !worker_observation_ok(job.observation, resize, v3) ||
                (state.worker_started && job.observation.event != state.worker_identity.event &&
                    !transition) ||
                (!state.worker_started
                        ? (job.op != HyprimateWindowWorkerBegin || job.advance_s != 0)
                        : job.op != HyprimateWindowWorkerAdvance))
                return fault("Invalid worker job");
            if (state.import_profile == ImportProfile::WindowWorkerV3Obstacles &&
                (!exchange->obstacles || !valid_worker_obstacles(*exchange->obstacles)))
                return fault("Invalid worker obstacles");
            if (!valid_worker_output_specs(output_specs) || parameters.size() > 64)
                return fault("Invalid worker metadata");
            for (const auto &parameter : parameters) {
                if (parameter.reserved || parameter.type > HyprimateVeC4)
                    return fault("Invalid worker parameter");
                const auto lanes = parameter.type == HyprimateVeC2   ? 2U
                                   : parameter.type == HyprimateVeC3 ? 3U
                                   : parameter.type == HyprimateVeC4 ? 4U
                                                                     : 1U;
                if (parameter.type == HyprimateBool && parameter.words[0] > 1)
                    return fault("Invalid worker boolean");
                if (parameter.type != HyprimateInt && parameter.type != HyprimateBool)
                    for (unsigned i = 0; i < lanes; ++i) {
                        float value = 0.0F;
                        std::memcpy(&value, &parameter.words[i], sizeof value);
                        if (!std::isfinite(value)) return fault("Invalid worker parameter");
                    }
                for (unsigned i = lanes; i < 4; ++i)
                    if (parameter.words[i]) return fault("Invalid worker parameter padding");
            }
            if (transition) state.worker_identity = job.observation;
            if (transition) state.worker_complete = false;
            if (!state.worker_started) state.worker_identity.event = job.observation.event;
            if (resizeJob || job.observation.event == HyprimateOpen) {
                const auto &o = job.observation;
                if (!state.worker_started) {
                    constexpr auto translated =
                        HyprimateWindowMotionSample | HyprimateWindowTranslated;
                    if (!v3 && resize && (o.motion_flags & translated) != translated)
                        return fault("Resize worker requires translated acquisition");
                    state.worker_identity = o;
                    state.worker_parameter_count = parameters.size();
                    std::copy(
                        parameters.begin(), parameters.end(), state.worker_parameters.begin());
                } else {
                    const auto &id = state.worker_identity;
                    if (o.acquisition_seed != id.acquisition_seed ||
                        o.event_seed != id.event_seed || o.scale != id.scale ||
                        !std::equal(
                            std::begin(o.screen), std::end(o.screen), std::begin(id.screen)) ||
                        !std::equal(std::begin(o.work_area),
                            std::end(o.work_area),
                            std::begin(id.work_area)) ||
                        (!resizeJob && (!std::ranges::equal(o.goal_body, id.goal_body) ||
                                           !std::ranges::equal(o.capture, id.capture))) ||
                        parameters.size() != state.worker_parameter_count ||
                        (!parameters.empty() && std::memcmp(parameters.data(),
                                                    state.worker_parameters.data(),
                                                    parameters.size_bytes()) != 0))
                        return fault(resizeJob ? "Incompatible resize worker identity"
                                               : "Incompatible open worker identity");
                }
            }
            if (fuel_per_quantum > std::numeric_limits<std::uint64_t>::max() / MAX_WORKER_QUANTA)
                return fault("Worker fuel budget overflow");
            auto pending = std::make_unique<WorkerInvocation>();
            pending->call.job = job;
            pending->call.parameters = parameters;
            pending->call.specs = output_specs;
            pending->call.exchange = exchange;
            pending->packet = &packet;
            pending->storage = storage;
            pending->fuel_limit = fuel_per_quantum * MAX_WORKER_QUANTA;
            pending->profile = profile;
            pending->started = profile ? SteadyClock::now() : SteadyClock::time_point{};
            if (exchange && !exchange->continuation_specs.empty()) {
                if (!v3 || !state.continuation_enabled ||
                    exchange->continuation_specs.size() > WORKER_MAX_CONTINUATIONS ||
                    exchange->continuation_specs.size() != exchange->continuation_buffers.size())
                    return fault("Invalid worker continuation admission");
                for (std::size_t i = 0; i < exchange->continuation_specs.size(); ++i) {
                    const auto &spec = exchange->continuation_specs[i];
                    if (!spec.stride || spec.stride % 4 || spec.stride > 256 || !spec.records ||
                        spec.records > 256 || !spec.bytes || spec.bytes > 65536 ||
                        std::uint64_t{spec.stride} * spec.records > spec.bytes ||
                        exchange->continuation_buffers[i].size() < spec.bytes)
                        return fault("Invalid worker continuation reservation");
                    pending->continuation_strides[i] = spec.stride;
                }
            }
            pending->continuation = {ContinuationPhase::ProducerProject,
                {pending->continuation_strides.data(),
                    exchange ? exchange->continuation_specs.size() : 0}};
            m_impl->worker = std::move(pending);
            state.continuation = m_impl->worker->continuation.strides.empty()
                                     ? nullptr
                                     : &m_impl->worker->continuation;
#ifdef WASMTIME_FEATURE_ASYNC
            if (auto *error =
                    wasmtime_context_fuel_async_yield_interval(state.context, fuel_per_quantum))
                return fault(error_message(error));
#endif
            if (auto *error = wasmtime_context_set_fuel(state.context, m_impl->worker->fuel_limit))
                return fault(error_message(error));
            // Counters describe this invocation only: reset here, then accumulate
            // state.* directly at completion (never subtract a prior invocation).
            state.calls = 0;
            state.math_calls = 0;
            state.math_host_calls = 0;
            state.transferred = 0;
            state.staged_count = 0;
            state.tick_active = state.busy = true;
            state.worker_publication_bytes =
                v3 ? (exchange->presentation_checkpoints
                             ? sizeof(HyprimateWindowWorkerPublicationV3)
                             : sizeof(HyprimateWindowWorkerPublicationV3Prefix))
                   : 0;
            state.window_host = worker_callback;
            state.host_context = &m_impl->worker->call;
            state.host_ns = profile ? &profile->host_ns : nullptr;
#ifdef WASMTIME_FEATURE_ASYNC
            m_impl->fiber_thread = std::this_thread::get_id();
            m_impl->fiber_result = {};
            m_impl->fiber_trap = nullptr;
            m_impl->fiber_error = nullptr;
            m_impl->worker->deadline = SteadyClock::now() + std::chrono::milliseconds{750};
            m_impl->future = wasmtime_func_call_async(state.context,
                &state.functions[0],
                nullptr,
                0,
                &m_impl->fiber_result,
                1,
                &m_impl->fiber_trap,
                &m_impl->fiber_error);
            if (!m_impl->future) return fault("Wasmtime async worker call allocation failed");
#else
            return fault("Worker profiles require Wasmtime async support");
#endif
        }
#ifdef WASMTIME_FEATURE_ASYNC
        if (m_impl->fiber_thread != std::this_thread::get_id())
            return fault("Worker future must be polled on its owning lane");
        if (SteadyClock::now() >= m_impl->worker->deadline)
            return fault("Worker wall deadline exceeded");
        if (!wasmtime_call_future_poll(m_impl->future)) return WorkerStatus::Pending;
        wasmtime_call_future_delete(m_impl->future);
        m_impl->future = nullptr;
        state.busy = false;
        state.window_host = nullptr;
        state.host_context = nullptr;
        state.host_ns = nullptr;
        state.worker_publication_bytes = 0;
        if (m_impl->worker->profile) {
            auto *stats = m_impl->worker->profile;
            stats->entry_calls += 1;
            stats->host_calls += static_cast<std::uint64_t>(state.calls);
            stats->math_calls += static_cast<std::uint64_t>(state.math_calls);
            stats->math_host_calls += static_cast<std::uint64_t>(state.math_host_calls);
            stats->transfer_bytes += static_cast<std::uint64_t>(state.transferred);
            stats->inclusive_ns += elapsed_ns(m_impl->worker->started, SteadyClock::now());
        }
        if (m_impl->fiber_error) {
            const auto message = error_message(std::exchange(m_impl->fiber_error, nullptr));
            return fault(message);
        }
        if (m_impl->fiber_trap) {
            const auto message = trap_message(std::exchange(m_impl->fiber_trap, nullptr));
            return fault(message);
        }
        if (m_impl->fiber_result.kind != WASMTIME_I32 || m_impl->fiber_result.of.i32 != 0) {
            wasmtime_val_unroot(&m_impl->fiber_result);
            return fault("WebAssembly worker entry point failed");
        }
        wasmtime_val_unroot(&m_impl->fiber_result);
#endif
        auto &call = m_impl->worker->call;
        const auto &active_job = call.job;
        const auto activeExchange = call.exchange;
        const auto activeSpecs = call.specs;
        const auto activeStorage = m_impl->worker->storage;
        auto &active_packet = *m_impl->worker->packet;
        if (m_impl->worker->profile) {
            std::uint64_t remaining{};
            if (auto *error = wasmtime_context_get_fuel(state.context, &remaining))
                return fault(error_message(error));
            if (remaining > m_impl->worker->fuel_limit) return fault("Invalid worker fuel balance");
            m_impl->worker->profile->worker_fuel += m_impl->worker->fuel_limit - remaining;
        }
        state.tick_active = false;
        state.readable = false;
        const hyprimate::ScopeExit clearContinuation{
            [&] noexcept { state.continuation = nullptr; }};
        const bool workerV3 = worker_v3_profile(state.import_profile);
        if (!call.read_job || !call.wrote_result || (workerV3 && !call.read_publication))
            return fault("Missing worker job, publication or result");
        if (workerV3 && active_job.op == HyprimateWindowWorkerBegin &&
            active_job.observation.event == HyprimateClose && !activeExchange->handoff.empty() &&
            !call.read_handoff)
            return fault("Close worker did not read its handoff");
        if (call.result.status == HyprimateWindowWorkerComplete) {
            if (call.wrote_pose || call.outputs || call.wrote_handoff ||
                std::ranges::any_of(call.continuations, [](const auto &v) { return v.bytes != 0; }))
                return fault("Complete worker returned pose data");
            state.worker_started = true;
            state.worker_serial = active_job.serial;
            state.worker_complete = true;
            m_impl->worker.reset();
            return WorkerStatus::Complete;
        }
        const auto expected = (std::uint32_t{1} << activeSpecs.size()) - 1;
        if (!call.wrote_pose || call.outputs != expected) return fault("Incomplete worker pose");
        if (workerV3 && activeExchange->handoff_bytes &&
            (active_job.observation.event == HyprimateMove ||
                active_job.observation.event == HyprimateResize) &&
            !call.wrote_handoff)
            return fault("Missing worker handoff");
        WorkerPacket candidate{};
        candidate.pose = call.pose;
        candidate.output_count = static_cast<std::uint32_t>(activeSpecs.size());
        candidate.continuations = call.continuations;
        candidate.source_token = activeExchange ? activeExchange->source.token : 0;
        const auto memorySize = wasmtime_memory_data_size(state.context, &state.memory);
        const auto *base = wasmtime_memory_data(state.context, &state.memory);
        std::size_t used{};
        for (std::size_t slot = 0; slot < activeSpecs.size(); ++slot) {
            const auto range = call.ranges[slot];
            if (range.size > WORKER_MAX_PAYLOAD_BYTES - used ||
                range.size > activeStorage.size() - used || range.offset > memorySize ||
                range.size > memorySize - range.offset || (range.size && !base))
                return fault("Worker output packet exceeds bounds");
            const auto *source = range.size ? base + range.offset : nullptr;
            const auto &spec = activeSpecs[slot];
            std::uint32_t maximum = 0;
            const auto width = spec.format == WorkerOutputFormat::U16 ? 2U : 4U;
            for (std::size_t at = 0; at < range.size; at += width) {
                if (spec.format == WorkerOutputFormat::F32) {
                    float value = 0.0F;
                    std::memcpy(&value, source + at, sizeof value);
                    if (!std::isfinite(value)) return fault("Nonfinite worker output");
                } else {
                    std::uint32_t value = 0;
                    for (std::uint32_t byte = 0; byte < width; ++byte)
                        value |= static_cast<std::uint32_t>(source[at + byte]) << (8 * byte);
                    if (value >= spec.vertices) return fault("Worker index exceeds vertex count");
                    if (value > maximum) maximum = value;
                }
            }
            if (range.size) std::memcpy(activeStorage.data() + used, source, range.size);
            used += range.size;
            candidate.outputs[slot] = {static_cast<std::uint32_t>(used), maximum};
        }
        if (call.wrote_handoff) {
            const auto range = call.handoff;
            if (range.size > WORKER_MAX_PAYLOAD_BYTES - used ||
                range.size > activeStorage.size() - used || range.offset > memorySize ||
                range.size > memorySize - range.offset || !base)
                return fault("Worker handoff exceeds packet bounds");
            std::memcpy(activeStorage.data() + used, base + range.offset, range.size);
            used += range.size;
        }
        candidate.handoff_end = static_cast<std::uint32_t>(used);
        active_packet = candidate;
        state.worker_started = true;
        state.worker_serial = active_job.serial;
        m_impl->worker.reset();
        return WorkerStatus::Pose;
    }

    bool Instance::worker_pending() const noexcept {
#ifdef WASMTIME_FEATURE_ASYNC
        return m_impl && m_impl->worker && m_impl->future;
#else
        return false;
#endif
    }

    std::expected<void, std::string_view> Instance::cancel_worker() noexcept {
        if (!m_impl) return {};
#ifdef WASMTIME_FEATURE_ASYNC
        if (m_impl->future && m_impl->fiber_thread != std::this_thread::get_id())
            return std::unexpected("Worker future must be cancelled on its owning lane");
#endif
        auto &state = m_impl->state;
        if (m_impl->worker && m_impl->worker->call.exchange) {
            const auto &call = m_impl->worker->call;
            for (std::size_t i = 0;
                i < call.continuations.size() && i < call.exchange->publication_receipts.size();
                ++i)
                if (call.continuations[i].correlation && call.exchange->publication_receipts[i])
                    call.exchange->publication_receipts[i]->finish(
                        call.continuations[i].correlation, animation::PublicationResult::Revoked);
        }
#ifdef WASMTIME_FEATURE_ASYNC
        if (m_impl->future) {
            wasmtime_call_future_delete(m_impl->future);
            m_impl->future = nullptr;
        }
        if (m_impl->fiber_trap) {
            wasm_trap_delete(m_impl->fiber_trap);
            m_impl->fiber_trap = nullptr;
        }
        if (m_impl->fiber_error) {
            wasmtime_error_delete(m_impl->fiber_error);
            m_impl->fiber_error = nullptr;
        }
#endif
        state.busy = false;
        state.tick_active = false;
        state.readable = false;
        state.staged_count = 0;
        state.window_host = nullptr;
        state.host_context = nullptr;
        state.host_ns = nullptr;
        state.worker_publication_bytes = 0;
        state.continuation = nullptr;
        m_impl->worker.reset();
        return {};
    }

    std::expected<void, std::string> Instance::with_read_range(
        std::uint32_t offset, std::uint32_t size, ReadRange read, void *context) {
        if (!m_impl || !m_impl->initialized) return std::unexpected("Instance is not initialized");
        auto &state = m_impl->state;
        if (state.busy) return std::unexpected("Instance Store is already in use");
        // NOLINTNEXTLINE(misc-const-correctness): reassigned under probe
        bool window_read_profile = lifecycle_profile(state.import_profile);
#ifdef HYPRIMATE_PAPER_OPEN_FIBER_PROBE
        window_read_profile =
            window_read_profile || (state.import_profile == ImportProfile::PaperOpenFiberProbe);
#endif
        if (!window_read_profile || !state.readable)
            return std::unexpected("No successfully completed window execution is available");
        if (!read) return std::unexpected("Read callback must not be null");
        const auto memorySize = wasmtime_memory_data_size(state.context, &state.memory);
        const auto *base = wasmtime_memory_data(state.context, &state.memory);
        if ((offset & 3U) != 0 || (size & 3U) != 0 || (size == 0 && offset != 0) ||
            static_cast<std::size_t>(offset) > memorySize ||
            static_cast<std::size_t>(size) > memorySize - offset || (size != 0 && !base))
            return std::unexpected("Read range is invalid");
        bool staged = false;
        for (std::size_t i = 0; i < state.staged_count; ++i) {
            const auto &range = state.staged[i];
            if (offset >= range.offset && offset - range.offset <= range.size &&
                size <= range.size - (offset - range.offset) &&
                (size != 0 || (offset == 0 && range.offset == 0 && range.size == 0))) {
                staged = true;
                break;
            }
        }
        if (!staged)
            return std::unexpected(
                "Read range was not staged by the last successful window export");
        state.busy = true;
        const hyprimate::ScopeExit release{[&] noexcept { state.busy = false; }};
        try {
            const auto *data = size == 0 ? base : base + offset;
            return read(context,
                std::span<const std::byte>(reinterpret_cast<const std::byte *>(data), size));
        } catch (const std::exception &error) {
            return std::unexpected(error.what());
        } catch (...) {
            return std::unexpected("Read callback threw an exception");
        }
    }
}  // namespace hyprimate::wasm

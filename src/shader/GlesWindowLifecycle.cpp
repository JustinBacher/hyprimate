#include <atomic>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ranges>

#include "ContinuationHost.hpp"
#include "GlesRuntimePrivate.hpp"
#include "diagnostics/WindowResizeTrace.hpp"
#include "diagnostics/WorkerReceiptMarker.hpp"
#include "shared/ScopeExit.hpp"
#include "window/ContinuationBroker.hpp"
#include "window/PublicationReceipt.hpp"

namespace hyprimate::shader {
    using namespace gles_detail;
    bool motion_pose_current(std::uint64_t now,
        std::uint64_t tick,
        const std::array<double, 4> &capture,
        const double (&current)[4],
        bool resize) noexcept {
        if (tick > now || now - tick > 3) return false;
        if (!resize) return true;
        return (capture[0] == current[0] || capture[0] + capture[2] == current[0] + current[2]) &&
               (capture[1] == current[1] || capture[1] + capture[3] == current[1] + current[3]);
    }
    static_assert(MAX_FUEL_PER_QUANTUM == wasm::MAX_WORKER_FUEL_PER_QUANTUM,
        "package and runtime must agree on the lifecycle fuel cap");
    namespace {
        void report_worker_overload() noexcept {
            using Clock = std::chrono::steady_clock;
            const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch())
                                   .count();
            static std::atomic<std::int64_t> next{};
            auto deadline = next.load(std::memory_order_relaxed);
            if (stamp >= deadline && next.compare_exchange_strong(deadline,
                                         stamp + 5'000'000'000LL,
                                         std::memory_order_relaxed,
                                         std::memory_order_relaxed))
                std::fprintf(
                    stderr, "[hyprimate] window worker overloaded; animation time is stretching\n");
        }
        bool box(const double (&v)[4], bool positive = false) {
            return std::ranges::all_of(v, [](double x) { return std::isfinite(x); }) &&
                   (!positive || (v[2] > 0 && v[3] > 0 && std::isfinite(v[0] + v[2]) &&
                                     std::isfinite(v[1] + v[3])));
        }
        bool zero_box(const double (&v)[4]) {
            return std::ranges::all_of(v, [](double x) { return x == 0; });
        }
        bool observation_ok(const HyprimateWindowObservationV1 &v, unsigned phase) {
            const auto finite = [](double x) { return std::isfinite(x); };
            return v.tick && v.event <= HyprimateResize &&
                   (v.previous_event == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT ||
                       v.previous_event <= HyprimateResize) &&
                   v.phase == phase && !v.reserved && !(v.flags & ~0x1FFFU) &&
                   !(v.motion_flags & ~0xFFU) && v.edge <= HyprimateWindowEdgeRight &&
                   v.opening_edge <= HyprimateWindowEdgeRight && finite(v.delta_s) &&
                   v.delta_s >= 0 && finite(v.event_elapsed_s) && v.event_elapsed_s >= 0 &&
                   finite(v.sample_s) && finite(v.requested_duration_s) && finite(v.scale) &&
                   v.scale > 0 && box(v.body, true) && box(v.capture, true) &&
                   box(v.goal_body, true) && box(v.rest_capture, true) && box(v.screen, true) &&
                   box(v.work_area, true) && box(v.motion_from_body) &&
                   box(v.motion_from_capture) && box(v.motion_body) && box(v.motion_capture) &&
                   box(v.presented_body) && box(v.previous_presented_body) &&
                   std::ranges::all_of(v.pointer, finite) &&
                   std::ranges::all_of(v.edge_frame, finite) &&
                   ((v.flags & HyprimateWindowPointerValid) ||
                       (v.pointer[0] == 0 && v.pointer[1] == 0)) &&
                   (v.edge != HyprimateWindowEdgeNone ||
                       std::ranges::all_of(v.edge_frame, [](double x) { return x == 0; })) &&
                   ((v.motion_flags & HyprimateWindowMotionSample) ||
                       (!(v.motion_flags & (HyprimateWindowTranslated | HyprimateWindowResized |
                                               HyprimateWindowCaptureChanged)) &&
                           zero_box(v.motion_from_body) && zero_box(v.motion_from_capture) &&
                           zero_box(v.motion_body) && zero_box(v.motion_capture))) &&
                   ((v.motion_flags & HyprimateWindowPresentedGeometry) ||
                       (zero_box(v.presented_body) && zero_box(v.previous_presented_body)));
        }
        bool bank_ok(const Package &package, const Values &values) {
            if (values.size() != package.parameters.size()) return false;
            for (std::size_t i = 0; i < values.size(); ++i) {
                const auto &p = package.parameters[i];
                const auto &v = values[i];
                if (v.type != p.initial.type) return false;
                if (v.type == ValueType::Bool) {
                    if (v.integer != 0 && v.integer != 1) return false;
                } else if (v.type == ValueType::Int) {
                    if (v.integer < p.minimum || v.integer > p.maximum) return false;
                } else {
                    const unsigned n = v.type == ValueType::Vec2   ? 2
                                       : v.type == ValueType::Vec3 ? 3
                                       : v.type == ValueType::Vec4 ? 4
                                                                   : 1;
                    for (unsigned j = 0; j < n; ++j)
                        if (!std::isfinite(v.numbers[j]) || v.numbers[j] < p.minimum ||
                            v.numbers[j] > p.maximum)
                            return false;
                }
            }
            return true;
        }
        bool step_ok(const HyprimateWindowStepResultV1 &v, unsigned event, bool may_drive) {
            if (v.status > HyprimateWindowComplete || v.action > HyprimateWindowRelease ||
                v.reserved[0] || v.reserved[1] || !box(v.body))
                return false;
            if (v.action == HyprimateWindowDrive)
                return may_drive && event == HyprimateOpen && v.status == HyprimateWindowDraw &&
                       box(v.body, true);
            if (v.action == HyprimateWindowRelease && event == HyprimateClose) return false;
            return std::ranges::all_of(v.body, [](double x) { return x == 0; });
        }
        bool pose_ok(const HyprimateWindowPoseResultV1 &v) {
            if ((v.flags & ~HyprimateWindowClipPresent) || !box(v.bounds, true) || !box(v.clip) ||
                !std::isfinite(v.progress))
                return false;
            if (!(v.flags & HyprimateWindowClipPresent))
                return std::ranges::all_of(v.clip, [](double x) { return x == 0; });
            return box(v.clip, true) && v.clip[0] >= v.bounds[0] && v.clip[1] >= v.bounds[1] &&
                   v.clip[0] + v.clip[2] <= v.bounds[0] + v.bounds[2] &&
                   v.clip[1] + v.clip[3] <= v.bounds[1] + v.bounds[3];
        }
        bool frame_ok(const Frame &f) {
            const auto finite = [](float x) { return std::isfinite(x); };
            return finite(f.progress) && finite(f.elapsed) && finite(f.delta) &&
                   finite(f.duration) && finite(f.width) && finite(f.height) && finite(f.scale) &&
                   f.width > 0 && f.height > 0 && f.scale > 0 && finite(f.pointer_x) &&
                   finite(f.pointer_y) && finite(f.direction) &&
                   std::ranges::all_of(f.geometry, finite) &&
                   std::ranges::all_of(f.previous_geometry, finite) &&
                   std::ranges::all_of(f.velocity, finite);
        }
        bool project_frame(
            Frame &frame, const HyprimateWindowObservationV1 &input, unsigned demand) {
            const auto fits = [](double value) { return std::abs(value) <= FLT_MAX; };
            std::ranges::copy(input.capture, frame.window_capture.begin());
            const auto demands = [demand](Uniform uniform) {
                return (demand & window_input_bit(uniform)) != 0;
            };
            if (demands(WindowBody)) {
                if (!std::ranges::all_of(input.body, fits)) return false;
                std::ranges::copy(input.body, frame.window_body.begin());
            }
            if (demands(WindowGoalBody)) {
                if (!std::ranges::all_of(input.goal_body, fits)) return false;
                std::ranges::copy(input.goal_body, frame.window_goal_body.begin());
            }
            double xy[2];
            if (demands(WindowCursor) || demands(WindowCursorValid)) {
                frame.window_cursor = {};
                frame.window_cursor_valid =
                    hyprimate_window_local_cursor(&input, xy) && fits(xy[0]) && fits(xy[1]);
                if (demands(WindowCursor) && frame.window_cursor_valid)
                    frame.window_cursor = {static_cast<float>(xy[0]), static_cast<float>(xy[1])};
            }
            if (demands(DragVelocity) || demands(DragVelocityValid)) {
                frame.drag_velocity = {};
                frame.drag_velocity_valid =
                    hyprimate_window_drag_velocity(&input, xy) && fits(xy[0]) && fits(xy[1]);
                if (demands(DragVelocity) && frame.drag_velocity_valid)
                    frame.drag_velocity = {static_cast<float>(xy[0]), static_cast<float>(xy[1])};
            }
            return true;
        }
        bool same_extent(const double (&a)[4], const double (&b)[4]) {
            return a[2] == b[2] && a[3] == b[3];
        }
        bool same_box(const double (&a)[4], const double (&b)[4]) {
            return std::equal(std::begin(a), std::end(a), std::begin(b));
        }
        bool output_layout_ok(const HyprimateWindowOutputLayoutV1 &layout) {
            if (layout.reserved || !layout.count || layout.count > HYPRIMATE_WINDOW_MAX_OUTPUTS ||
                !box(layout.owner, true))
                return false;
            bool has_owner = false;
            for (std::size_t i = 0; i < HYPRIMATE_WINDOW_MAX_OUTPUTS; ++i) {
                if (i < layout.count) {
                    if (!box(layout.boxes[i], true)) return false;
                    has_owner |= same_box(layout.owner, layout.boxes[i]);
                } else if (!zero_box(layout.boxes[i]))
                    return false;
            }
            return has_owner;
        }
        // Why the last worker key check failed, for the fault message.
        thread_local const char *worker_key_problem = nullptr;
        bool worker_key_ok(const HyprimateWindowObservationV1 &input,
            const HyprimateWindowObservationV1 &original,
            bool normalized,
            bool resizable,
            bool open_at_goal = false) {
            worker_key_problem = "open or close key";
            if (input.event == original.event &&
                (input.event == HyprimateOpen || input.event == HyprimateClose) &&
                (input.edge != original.edge ||
                    !std::ranges::equal(input.edge_frame, original.edge_frame)))
                return false;
            if (input.event == HyprimateClose) {
                return resizable && (input.flags & HyprimateWindowDying) &&
                       !(input.flags & HyprimateWindowWorkspaceBypass) && input.sample_s >= 0 &&
                       input.acquisition_seed == original.acquisition_seed &&
                       input.scale == original.scale &&
                       same_extent(input.screen, original.screen) &&
                       same_box(input.work_area, original.work_area);
            }
            if (input.event == HyprimateOpen) {
                return !normalized && input.sample_s >= 0 &&
                       (input.flags & HyprimateWindowOpenEnabled) &&
                       !(input.flags &
                           (HyprimateWindowRetainedEventEntry | HyprimateWindowDying |
                               HyprimateWindowWorkspaceBypass | HyprimateWindowWorkspaceMoving |
                               HyprimateWindowResizeHeld)) &&
                       !(input.motion_flags & HyprimateWindowWorkspaceShifted) &&
                       input.previous_event == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT &&
                       input.acquisition_seed == original.acquisition_seed &&
                       input.event_seed == original.event_seed && input.scale == original.scale &&
                       same_box(input.goal_body, original.goal_body) &&
                       same_box(input.screen, original.screen) &&
                       same_box(input.work_area, original.work_area) &&
                       (!open_at_goal || (same_box(input.body, original.goal_body) &&
                                             same_box(input.capture, input.rest_capture)));
            }
            const auto reject = [](const char *reason) {
                worker_key_problem = reason;
                return false;
            };
            constexpr auto inactive = HyprimateWindowRetainedEventEntry | HyprimateWindowDying |
                                      HyprimateWindowWorkspaceBypass |
                                      HyprimateWindowWorkspaceMoving;
            if (input.event == HyprimateResize && (normalized || resizable)) {
                if (input.sample_s < 0) return reject("negative sample time");
                if (!(input.flags & HyprimateWindowMovementEnabled))
                    return reject("movement disabled");
                if (input.flags & inactive)
                    return reject("retained, dying, bypassed or workspace moving");
                if (input.motion_flags & HyprimateWindowWorkspaceShifted)
                    return reject("workspace shifted");
                if (input.acquisition_seed != original.acquisition_seed ||
                    input.event_seed != original.event_seed)
                    return reject("seed changed");
                if ((normalized && !resizable && input.scale != 1) || input.scale != original.scale)
                    return reject("scale changed");
                if (!same_box(input.screen, original.screen)) return reject("screen changed");
                if (!same_box(input.work_area, original.work_area))
                    return reject("work area changed");
                if ((input.motion_flags & HyprimateWindowMotionSample) &&
                    !(box(input.motion_from_body, true) && box(input.motion_from_capture, true) &&
                        box(input.motion_body, true) && box(input.motion_capture, true)))
                    return reject("invalid motion sample");
                return true;
            }
            if (input.event != HyprimateMove) return reject("unsupported event");
            if (input.sample_s < 0) return reject("negative sample time");
            if (!(input.flags & HyprimateWindowMovementEnabled)) return reject("movement disabled");
            if (input.flags & (inactive | HyprimateWindowResizeHeld))
                return reject("retained, dying, bypassed, workspace moving or resize held");
            if (input.motion_flags & HyprimateWindowResized) return reject("resized during Move");
            if (input.motion_flags & HyprimateWindowWorkspaceShifted)
                return reject("workspace shifted");
            if (input.acquisition_seed != original.acquisition_seed ||
                input.event_seed != original.event_seed)
                return reject("seed changed");
            if ((normalized && !resizable && input.scale != 1) || input.scale != original.scale)
                return reject("scale changed");
            if (!same_extent(input.body, original.body) ||
                !same_extent(input.capture, original.capture) ||
                !same_extent(input.goal_body, original.goal_body) ||
                !same_extent(input.rest_capture, original.rest_capture))
                return reject("window size changed during Move");
            if (!same_box(input.screen, original.screen)) return reject("screen changed");
            if (!same_box(input.work_area, original.work_area)) return reject("work area changed");
            if ((input.motion_flags & HyprimateWindowMotionSample) &&
                !(box(input.motion_from_body, true) && box(input.motion_from_capture, true) &&
                    box(input.motion_body, true) && box(input.motion_capture, true) &&
                    same_extent(input.motion_from_body, original.body) &&
                    same_extent(input.motion_body, original.body) &&
                    same_extent(input.motion_from_capture, original.capture) &&
                    same_extent(input.motion_capture, original.capture)))
                return reject("motion sample size changed");
            return true;
        }
    }  // namespace

    bool Instance::Impl::WasmExecutionUnit::run_window_cpu(const Program::Impl &program,
        std::size_t index,
        const HyprimateWindowObservationV1 &observation,
        HyprimateWindowStepResultV1 *step,
        HyprimateWindowPoseResultV1 *pose,
        std::string &error,
        std::uint64_t required_parameters) {
        const auto &pass = program.PACKAGE.passes[index];
        struct Call {
            const Package &package;
            CpuState &cpu;
            const Pass &pass;
            const HyprimateWindowObservationV1 &observation;
            HyprimateWindowStepResultV1 *step;
            HyprimateWindowPoseResultV1 *pose;
            std::string &error;
            std::uint32_t outputs = 0;
            std::uint64_t required, written = 0;
            bool result = false;
        } call{
            program.PACKAGE, *state, pass, observation, step, pose, error, 0, required_parameters};
        const auto callback = [](void *opaque,
                                  wasm::Operation op,
                                  std::uint32_t slot,
                                  std::uint32_t offset,
                                  std::span<std::byte> data) -> std::int32_t {
            auto &c = *static_cast<Call *>(opaque);
            auto &cpu = c.cpu;
            const auto reject = [&](const char *message) {
                c.error = message;
                return -1;
            };
            switch (op) {
                case wasm::Operation::WindowLastPromotedTick:
                    std::memcpy(data.data(),
                        &cpu.window->committed.tick,
                        sizeof cpu.window->committed.tick);
                    return 0;
                case wasm::Operation::WindowEdgeSides:
                    return static_cast<std::int32_t>(cpu.window->edge_sides);
                case wasm::Operation::WindowObservation:
                    std::memcpy(data.data(), &c.observation, sizeof c.observation);
                    return 0;
                case wasm::Operation::WindowOutputLayout: {
                    const auto *layout = cpu.window->output_layout;
                    if (!c.step || c.observation.phase != HyprimateWindowObserve ||
                        (c.observation.event != HyprimateMove &&
                            c.observation.event != HyprimateResize) ||
                        (c.observation.flags & HyprimateWindowWorkspaceBypass) ||
                        !c.package.window_lifecycle->output_layout || !layout ||
                        !cpu.window->output_layout_valid)
                        return HyprimateWindowOutputLayoutUnavailable;
                    std::memcpy(data.data(), layout, sizeof *layout);
                    return HyprimateWindowOutputLayoutOk;
                }
                case wasm::Operation::ContinuationCanStage:
                    return cpu.window->continuation_ingress && (c.step || c.pose) && slot < 8 &&
                                   (cpu.window->continuation_ingress->reserved_declarations &
                                       (1U << slot)) &&
                                   slot < c.package.continuations.size() &&
                                   c.package.continuations[slot].ingress ==
                                       cpu.window->continuation_kind &&
                                   (!cpu.window->publication_receipts[slot] ||
                                       cpu.window->publication_receipts[slot]->ready())
                               ? 1
                               : 0;
                case wasm::Operation::ContinuationPublicationResult:
                case wasm::Operation::ContinuationPublicationResultV4: {
                    if (slot >= c.package.continuations.size() || slot >= 8)
                        return reject("undeclared continuation publication result");
                    const auto &receipt = cpu.window->publication_receipts[slot];
                    const auto snapshotValue =
                        !receipt ? animation::PublicationSnapshot{}
                        : op == wasm::Operation::ContinuationPublicationResultV4
                            ? receipt->fifo_snapshot()
                            : receipt->snapshot();
                    const HyprimateContinuationPublicationV2 resultValue{
                        snapshotValue.id, static_cast<std::uint32_t>(snapshotValue.result), 0};
                    std::memcpy(data.data(), &resultValue, sizeof resultValue);
                    return 0;
                }
                case wasm::Operation::ContinuationAcknowledgeV4: {
                    if (slot >= c.package.continuations.size() || slot >= 8)
                        return reject("undeclared continuation acknowledgment");
                    std::uint64_t id{};
                    std::memcpy(&id, data.data(), sizeof id);
                    const auto &receipt = cpu.window->publication_receipts[slot];
                    return receipt && receipt->acknowledge(id) ? 0 : 1;
                }
                case wasm::Operation::ContinuationObserveGeometry: {
                    const auto *ingress = cpu.window->continuation_ingress;
                    if (!ingress || !ingress->observe_geometry ||
                        !((c.step && c.observation.phase == HyprimateWindowObserve &&
                              cpu.window->continuation_kind ==
                                  animation::PublicationKind::ApprovedPrepaintObservation) ||
                            (c.pose && c.observation.phase == HyprimateWindowProject &&
                                cpu.window->continuation_kind ==
                                    animation::PublicationKind::AcceptedOwnerDraw)))
                        return reject("translated continuation geometry unavailable");
                    const auto &geometry = *ingress->observe_geometry;
                    if (geometry.reserved || (geometry.flags & ~HyprimateContinuationHasMotion) ||
                        !std::isfinite(geometry.presentation_offset[0]) ||
                        !std::isfinite(geometry.presentation_offset[1]) ||
                        !box(geometry.body, true) || !box(geometry.capture, true) ||
                        ((geometry.flags & HyprimateContinuationHasMotion)
                                ? !box(geometry.from_capture, true)
                                : !zero_box(geometry.from_capture)))
                        return reject("invalid translated continuation geometry");
                    std::memcpy(data.data(), &geometry, sizeof geometry);
                    return 0;
                }
                case wasm::Operation::ContinuationStageRecords:
                case wasm::Operation::ContinuationStageRecordsV2:
                case wasm::Operation::ContinuationStageRecordsV4: {
                    auto *ingress = cpu.window->continuation_ingress;
                    const auto &declarations = c.package.continuations;
                    if (slot >= declarations.size() || slot >= 8 ||
                        declarations[slot].ingress != cpu.window->continuation_kind)
                        return reject("undeclared continuation ingress");
                    if (!ingress || !(ingress->reserved_declarations & (1U << slot)) ||
                        ingress->count >= ingress->staged.size()) {
                        if (op == wasm::Operation::ContinuationStageRecordsV4) return 1;
                        return reject("undeclared continuation ingress");
                    }
                    std::uint64_t correlation = 0;
                    std::shared_ptr<animation::PublicationReceipt> receipt;
                    if (op == wasm::Operation::ContinuationStageRecordsV2 ||
                        op == wasm::Operation::ContinuationStageRecordsV4) {
                        const auto header = op == wasm::Operation::ContinuationStageRecordsV4
                                                ? sizeof(HyprimateContinuationBatchV3)
                                                : sizeof correlation;
                        if (data.size() < header) return reject("invalid continuation correlation");
                        std::memcpy(&correlation, data.data(), sizeof correlation);
                        if (op == wasm::Operation::ContinuationStageRecordsV4) {
                            std::uint64_t token{};
                            std::memcpy(&token, data.data() + sizeof correlation, sizeof token);
                            if (token) return 1;
                        }
                        data = data.subspan(header);
                        auto &cell = cpu.window->publication_receipts[slot];
                        if (!cell) cell = std::make_shared<animation::PublicationReceipt>();
                        receipt = cell;
                    }
                    const auto &decl = declarations[slot];
                    const auto countValue = data.size() / decl.limits.stride;
                    if (!valid_continuation_records(
                            decl, static_cast<std::uint32_t>(countValue), data))
                        return reject("invalid continuation record packet");
                    for (std::size_t i = 0; i < ingress->count; ++i)
                        if (ingress->staged[i].declaration == slot)
                            return op == wasm::Operation::ContinuationStageRecordsV2 ||
                                           op == wasm::Operation::ContinuationStageRecordsV4
                                       ? 1
                                       : reject("duplicate continuation packet");
                    if (receipt && !(op == wasm::Operation::ContinuationStageRecordsV4
                                           ? receipt->begin_fifo(correlation)
                                           : receipt->begin(correlation)))
                        return 1;
                    auto staged = ingress->host.stage_records(ingress->handle,
                        ingress->producer,
                        static_cast<std::uint8_t>(slot),
                        ingress->revision,
                        ingress->sample,
                        static_cast<std::uint16_t>(countValue),
                        data,
                        ingress->window,
                        ingress->progress);
                    if (!staged) {
                        if (receipt)
                            receipt->finish(correlation, animation::PublicationResult::Rejected);
                        if (op == wasm::Operation::ContinuationStageRecordsV4) return 0;
                        return reject("continuation staging rejected");
                    }
                    if (receipt &&
                        !ingress->host.bind_publication_receipt(*staged, receipt, correlation)) {
                        ingress->host.discard_staged(*staged);
                        receipt->finish(correlation, animation::PublicationResult::Rejected);
                        if (op == wasm::Operation::ContinuationStageRecordsV4) return 0;
                        return reject("continuation receipt binding rejected");
                    }
                    ingress->staged[ingress->count++] = *staged;
                    return 0;
                }
                case wasm::Operation::WorkerStageHandoff: {
                    const auto &profile = *c.package.window_lifecycle;
                    auto size = profile.handoff_bytes.value_or(0);
                    // Field-backed handoffs stage only the guest prefix. Geometry stays on
                    // the device until a caller takes the committed handoff.
                    if (profile.handoff_field) {
                        const auto &field = c.package.fields[*profile.handoff_field];
                        size -= compute::field_layout({field.type, *field.domain})->logical_bytes;
                    }
                    auto &staged = cpu.window->staged_handoff;
                    if (!c.pose || !size || data.size() != size || !staged.bytes.empty() ||
                        (c.observation.event != HyprimateMove &&
                            c.observation.event != HyprimateResize))
                        return reject("unexpected or invalid window handoff");
                    staged.bytes.assign(data.begin(), data.end());
                    staged.serial = c.observation.tick;
                    return 0;
                }
                case wasm::Operation::WindowStepResult:
                    if (!c.step || c.result) return reject("unexpected or duplicate step result");
                    std::memcpy(c.step, data.data(), sizeof *c.step);
                    c.result = true;
                    return 0;
                case wasm::Operation::WindowPoseResult:
                    if (!c.pose || c.result) return reject("unexpected or duplicate pose result");
                    std::memcpy(c.pose, data.data(), sizeof *c.pose);
                    c.result = true;
                    return 0;
                case wasm::Operation::Parameter: {
                    if (slot >= cpu.values.size()) return reject("parameter index out of range");
                    const auto wireValue = encode_window_parameter(cpu.values[slot]);
                    std::memcpy(data.data(), &wireValue, sizeof wireValue);
                    return 0;
                }
                case wasm::Operation::SetParameter: {
                    const auto &capture = c.package.window_lifecycle->capture_projection;
                    if (slot >= c.pass.cpu_parameters.size())
                        return reject("undeclared parameter write");
                    const auto iValue = c.pass.cpu_parameters[slot];
                    if (!c.pose && !(c.step && capture &&
                                       std::ranges::find(capture->model_parameters, iValue) !=
                                           capture->model_parameters.end()))
                        return reject("undeclared parameter write");
                    HyprimateParameterV1 wire{};
                    std::memcpy(&wire, data.data(), sizeof wire);
                    if (!decode_window_parameter(
                            wire, c.package.parameters[iValue], cpu.values[iValue]))
                        return reject("invalid typed parameter value");
                    if (c.required) c.written |= std::uint64_t{1} << iValue;
                    return 0;
                }
                case wasm::Operation::OutputInfo: {
                    if (slot >= c.pass.outputs.size()) return reject("undeclared output slot");
                    const auto ref = c.pass.outputs[slot];
                    const HyprimateOutputV1 wireValue2{HyprimateBuffer,
                        static_cast<std::uint32_t>(c.package.buffers[ref.index].bytes),
                        0,
                        0,
                        0,
                        0};
                    std::memcpy(data.data(), &wireValue2, sizeof wireValue2);
                    return 0;
                }
                case wasm::Operation::WindowStageOutput: {
                    if (!c.pose || slot >= c.pass.outputs.size())
                        return reject("undeclared staged output");
                    const auto mask = std::uint32_t{1} << slot;
                    if (c.outputs & mask) return reject("duplicate staged output");
                    const auto refValue = c.pass.outputs[slot];
                    if (data.size() > c.package.buffers[refValue.index].bytes)
                        return reject("staged output exceeds capacity");
                    cpu.window->ranges[slot] = {offset, static_cast<std::uint32_t>(data.size())};
                    c.outputs |= mask;
                    return 0;
                }
                default:
                    return reject("operation unavailable to window lifecycle");
            }
        };
        std::array<std::uint16_t, animation::ContinuationBroker::MAX_DECLARATIONS> strides{};
        const auto &declarations = program.PACKAGE.continuations;
        for (std::size_t i = 0; i < declarations.size(); ++i)
            strides[i] = declarations[i].limits.stride;
        const bool staging = !declarations.empty() && (step || pose);
        const wasm::ContinuationInvocation invocation{
            pose ? wasm::ContinuationPhase::ProducerProject
                 : wasm::ContinuationPhase::ProducerObserve,
            {strides.data(), declarations.size()}};
        const auto executed =
            staging
                ? state->instance.run_continuation(program.passes[index].cpu_function,
                      callback,
                      &call,
                      invocation,
                      profile_statistics())
                : state->instance.run_window(
                      program.passes[index].cpu_function, callback, &call, profile_statistics());
        if (!executed)
            return fail(error, pass.name + ": " + (error.empty() ? executed.error() : error));
        if ((step || pose) && !call.result) return fail(error, pass.name + ": missing result");
        if (pose && call.outputs != (std::uint32_t{1} << pass.outputs.size()) - 1)
            return fail(error, pass.name + ": missing staged output");
        if ((call.written & call.required) != call.required)
            return fail(error, pass.name + ": missing required GPU update parameter write");
        return true;
    }

    bool Instance::set_window_obstacles(const HyprimateWindowWorkerObstaclesV3 &obstacles) {
        if (!m_impl || m_impl->transaction.faulted || !m_impl->guest.window() ||
            !m_impl->owner->PACKAGE.window_lifecycle ||
            !m_impl->owner->PACKAGE.window_lifecycle->worker_obstacles ||
            !wasm::valid_worker_obstacles(obstacles))
            return false;
        m_impl->guest.window()->obstacles = obstacles;
        return true;
    }

    bool Instance::observe_window(const HyprimateWindowObservationV1 &input,
        const Values &values,
        HyprimateWindowStepResultV1 &result,
        std::string &error,
        std::uint32_t edge_sides) {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window())
            return fail(error, "no usable window lifecycle instance");
        auto &self = *m_impl;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        auto &live = self.smoke_live;
        const bool live_observe = input.event == HyprimateClose && live.frames < 4 &&
                                  !self.capture_lane_role && smoke_live_timing_enabled();
        if (live_observe) {
            live.tick = input.tick;
            live.observe_wall = live.observe_cpu = live.project_wall = live.project_cpu = 0;
        }
#endif
        auto &w = *self.guest.window();
        const auto &package = self.owner->PACKAGE;
        const auto &profile = *package.window_lifecycle;
        if (profile.worker_version) {
            if (input.tick <= w.accepted_tick)
                return fail(error, "duplicate or older worker window observation");
            const bool open = input.event == HyprimateOpen;
            const bool closing = profile.worker_version == 3 && input.event == HyprimateClose;
            const bool transition =
                closing && w.worker->closing_requested && w.observation.event == HyprimateOpen;
            const auto &baseline = open && w.worker->lease ? w.worker->pending
                                   : w.accepted_tick       ? w.observation
                                                           : input;
            const auto &edge_rule = open ? profile.open_edge : profile.close_edge;
            const bool edgeRequired =
                (open || closing) && edge_rule && !edge_rule->preferred_parameter;
            // Name the first failed condition so a live fault is diagnosable.
            const char *invalid =
                !observation_ok(input, HyprimateWindowObserve) ? "malformed observation"
                : std::ranges::find(package.events, static_cast<Event>(input.event)) ==
                        package.events.end()
                    ? "event not declared by the package"
                : w.accepted_tick && input.event != w.observation.event && !transition
                    ? "event changed"
                : w.worker->closing_requested && !transition ? "closing already requested"
                : edge_sides                                 ? "edge sides supplied"
                : edgeRequired && input.edge == HyprimateWindowEdgeNone ? "required edge missing"
                : !bank_ok(package, values)                             ? "parameter bank rejected"
                : w.have_bank && w.bank != values && !transition        ? "parameter bank changed"
                : !worker_key_ok(input,
                      baseline,
                      profile.normalized_worker(),
                      profile.worker_version == 3,
                      open && w.worker->lease)
                    ? (worker_key_problem ? worker_key_problem : "worker key mismatch")
                : open && w.worker->lease && !same_box(input.capture, baseline.capture)
                    ? "leased capture changed"
                : w.worker->completed ? "worker already completed"
                                      : nullptr;
            if (invalid) {
                self.transaction.faulted = true;
                self.guest.cancel_window_worker();
                return fail(error,
                    std::string{"invalid or incompatible worker window observation: "} + invalid);
            }
            if (!w.have_bank || transition) {
                w.bank = values;
                self.guest.state->values = values;
                w.have_bank = true;
            }
            w.worker->pending_authorization = false;
            w.worker->authorized_tick = 0;
            w.has_stage = false;
            w.projected = false;
            w.accepted_tick = input.tick;
            w.observation = input;
            w.step = {};
            w.step.status = HyprimateWindowDraw;
            if (open && profile.drive_body && (input.flags & HyprimateWindowEventEntry) &&
                !same_box(input.body, input.goal_body)) {
                w.step.action = HyprimateWindowDrive;
                std::copy(std::begin(input.goal_body),
                    std::end(input.goal_body),
                    std::begin(w.step.body));
            }
            result = w.step;
            return true;
        }
        if (!observation_ok(input, HyprimateWindowObserve) ||
            std::ranges::find(self.owner->PACKAGE.events, static_cast<Event>(input.event)) ==
                self.owner->PACKAGE.events.end() ||
            input.tick <= w.accepted_tick)
            return fail(error, "invalid or duplicate window observation");
        constexpr std::uint32_t directions =
            (1U << HyprimateWindowEdgeTop) | (1U << HyprimateWindowEdgeBottom) |
            (1U << HyprimateWindowEdgeLeft) | (1U << HyprimateWindowEdgeRight);
        constexpr std::uint32_t allowed =
            HyprimateWindowEdgeSidesAvailable | directions | HyprimateWindowEdgeSidesAlone;
        const bool openClose = input.event == HyprimateOpen || input.event == HyprimateClose;
        const bool authorized = package.window_lifecycle->edge_sides && openClose &&
                                !(input.flags & HyprimateWindowWorkspaceBypass);
        const auto directional = edge_sides & directions;
        if ((edge_sides & ~allowed) || (!authorized && edge_sides) ||
            ((edge_sides & HyprimateWindowEdgeSidesAvailable) == 0 && edge_sides) ||
            ((edge_sides & HyprimateWindowEdgeSidesAlone) && directional))
            return fail(error, "invalid window edge-sides mask");
        if ((!w.have_bank || w.bank != values) && !bank_ok(self.owner->PACKAGE, values))
            return fail(error, "invalid window parameter bank");
        const bool eventChanged = w.accepted_tick && input.event != w.observation.event;
        if (!w.have_bank || w.bank != values || eventChanged) {
            w.bank = values;
            self.guest.state->values = values;
            w.have_bank = true;
        }
        w.has_stage = false;
        w.projected = false;
        if (eventChanged && input.event == HyprimateClose) w.has_commit = false;
        if (auto started = self.guest.state->instance.begin_tick(
                profile.fuel_per_quantum.value_or(wasm::FUEL_PER_TICK));
            !started) {
            self.transaction.faulted = true;
            return fail(error, "WASM window tick: " + started.error());
        }
        w.edge_sides = edge_sides;
        auto wire = input;
        if (!w.initialized) {
            wire.phase = HyprimateWindowInitialize;
            if (!self.guest.run_window_cpu(*self.owner, 0, wire, nullptr, nullptr, error)) {
                self.transaction.faulted = true;
                return false;
            }
            w.initialized = true;
            ++self.stats.initialize_passes;
        }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        SmokeHostTimer observe_timer(live_observe ? &live.observe_wall : nullptr,
            live_observe ? &live.observe_cpu : nullptr);
#endif
        wire.phase = HyprimateWindowObserve;
        HyprimateWindowStepResultV1 step{};
        std::uint64_t required_model = 0;
        if (profile.capture_projection)
            for (const auto indexValue3 : profile.capture_projection->model_parameters)
                required_model |= std::uint64_t{1} << indexValue3;
        const auto beforeObserve = profile.capture_projection ? self.guest.state->values : Values{};
        if (!self.guest.run_window_cpu(
                *self.owner, 1, wire, &step, nullptr, error, required_model) ||
            (profile.capture_projection && !error.empty()) ||
            !step_ok(step, input.event, self.owner->PACKAGE.window_lifecycle->drive_body)) {
            if (profile.capture_projection) self.guest.state->values = beforeObserve;
            self.transaction.faulted = true;
            if (error.empty()) error = "invalid window step result";
            return false;
        }
        if (profile.capture_projection) {
            w.capture_model_values = w.bank;
            for (const auto index : profile.capture_projection->model_parameters)
                w.capture_model_values[index] = self.guest.state->values[index];
            w.capture_model_observation = input;
        }
        ++self.stats.update_passes;
        w.accepted_tick = input.tick;
        w.observation = input;
        w.step = step;
        if (step.status != HyprimateWindowDraw || (input.flags & HyprimateWindowWorkspaceBypass))
            w.has_commit = false;
        result = step;
        return true;
    }

    bool Instance::observe_window_with_output_layout(const HyprimateWindowObservationV1 &input,
        const Values &values,
        HyprimateWindowStepResultV1 &result,
        std::string &error,
        const HyprimateWindowOutputLayoutV1 &layout,
        std::uint32_t edge_sides) {
        if (!m_impl || !m_impl->guest.window())
            return fail(error, "no usable window lifecycle instance");
        const auto retained = m_impl;
        auto &window = *retained->guest.window();
        if (window.output_layout) return fail(error, "reentrant output layout observation");
        window.output_layout = &layout;
        window.output_layout_valid =
            retained->owner->PACKAGE.window_lifecycle &&
            retained->owner->PACKAGE.window_lifecycle->output_layout &&
            !retained->owner->PACKAGE.window_lifecycle->worker_version &&
            input.phase == HyprimateWindowObserve &&
            (input.event == HyprimateMove || input.event == HyprimateResize) &&
            !(input.flags & HyprimateWindowWorkspaceBypass) && output_layout_ok(layout);
        const hyprimate::ScopeExit guard{[&]() noexcept {
            window.output_layout = nullptr;
            window.output_layout_valid = false;
        }};
        return observe_window(input, values, result, error, edge_sides);
    }

    bool Instance::project_window(
        const HyprimateWindowObservationV1 &input, const Frame &frame, std::string &error) {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window())
            return fail(error, "no usable window lifecycle instance");
        auto &self = *m_impl;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        auto &live = self.smoke_live;
        const bool live_project = input.event == HyprimateClose && live.frames < 4 &&
                                  live.tick == input.tick && !self.capture_lane_role &&
                                  smoke_live_timing_enabled();
        SmokeHostTimer project_timer(live_project ? &live.project_wall : nullptr,
            live_project ? &live.project_cpu : nullptr);
#endif
        auto &w = *self.guest.window();
        if (self.owner->PACKAGE.window_lifecycle->worker_version)
            return fail(error, "worker profile requires worker projection");
        if (!observation_ok(input, HyprimateWindowProject) || input.delta_s != 0 ||
            input.tick != w.accepted_tick || input.event != w.observation.event ||
            input.acquisition_seed != w.observation.acquisition_seed ||
            input.event_seed != w.observation.event_seed ||
            input.previous_event != w.observation.previous_event ||
            input.event_elapsed_s != w.observation.event_elapsed_s ||
            input.requested_duration_s != w.observation.requested_duration_s ||
            input.scale != w.observation.scale || w.projected ||
            w.step.status != HyprimateWindowDraw ||
            ((input.flags | w.observation.flags) & HyprimateWindowWorkspaceBypass) ||
            frame.tick != input.tick || static_cast<std::uint32_t>(frame.event) != input.event ||
            !frame_ok(frame))
            return fail(error, "invalid or duplicate window projection");
        auto projected_frame = frame;
        if (!project_frame(projected_frame, input, self.owner->window_input_demand))
            return fail(error, "window bounds exceed GLSL range");
        w.has_stage = false;
        w.projected = true;
        w.staged_handoff.bytes.clear();
        w.staged_handoff.serial = 0;
        HyprimateWindowPoseResultV1 pose{};
        const auto &gpu = self.owner->PACKAGE.window_lifecycle->gpu_update;
        std::uint64_t required_parameter_writes = 0;
        for (const auto &group : self.owner->PACKAGE.window_lifecycle->compute_schedule)
            if (group.gate) required_parameter_writes |= std::uint64_t{1} << *group.gate;
        if (gpu) {
            if (self.gpu.first_owner.textures && gpu->extent_parameters) {
                for (const auto index : *gpu->extent_parameters)
                    required_parameter_writes |= std::uint64_t{1} << index;
            }
            if (gpu->run_parameter)
                required_parameter_writes |= std::uint64_t{1} << *gpu->run_parameter;
        }
        if (!self.guest.run_window_cpu(
                *self.owner, 2, input, nullptr, &pose, error, required_parameter_writes) ||
            !pose_ok(pose)) {
            self.transaction.faulted = true;
            if (error.empty()) error = "invalid window pose result";
            return false;
        }
        if (self.owner->PACKAGE.window_lifecycle->handoff_bytes &&
            (input.event == HyprimateMove || input.event == HyprimateResize) &&
            w.staged_handoff.bytes.empty()) {
            self.transaction.faulted = true;
            return fail(error, "missing window handoff");
        }
        return self.stage_window_pose(input, projected_frame, pose, error);
    }

    const HyprimateWindowObservationV1 *Instance::capture_model_observation() const noexcept {
        if (!m_impl || !m_impl->guest.window()) return nullptr;
        const auto &snapshot = m_impl->guest.window()->capture_model_observation;
        return snapshot ? &*snapshot : nullptr;
    }
    const WindowPose *Instance::capture_pose() const noexcept {
        if (!m_impl || !m_impl->capture_lane || !m_impl->capture_lane->guest.window() ||
            !m_impl->capture_lane->guest.window()->has_stage)
            return nullptr;
        return &m_impl->capture_lane->guest.window()->staged;
    }
    void Instance::discard_capture() noexcept {
        if (m_impl) m_impl->capture_lane.reset();
    }
    bool Instance::project_capture(
        const HyprimateWindowObservationV1 &input, const Frame &frame, std::string &error) {
        error.clear();
        const auto rejectValue = [&](const char *message) {
            discard_capture();
            return fail(error, message);
        };
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window() || !m_impl->owner->PACKAGE.window_lifecycle ||
            !m_impl->owner->PACKAGE.window_lifecycle->capture_projection ||
            !m_impl->owner->capture_export_index)
            return rejectValue("no usable capture projection");
        auto &parent = *m_impl;
        auto &source = *parent.guest.window();
        const auto &profile = *parent.owner->PACKAGE.window_lifecycle;
        const auto &capture = *profile.capture_projection;
        if (!source.capture_model_observation) return rejectValue("capture model unavailable");
        const auto &model = *source.capture_model_observation;
        if (!observation_ok(input, HyprimateWindowProject) || input.delta_s != 0 ||
            input.tick != model.tick || input.event != model.event ||
            input.acquisition_seed != model.acquisition_seed ||
            input.event_seed != model.event_seed || input.previous_event != model.previous_event ||
            input.event_elapsed_s != model.event_elapsed_s ||
            input.requested_duration_s != model.requested_duration_s ||
            input.scale != model.scale || (input.flags & HyprimateWindowWorkspaceBypass) ||
            frame.tick != input.tick || static_cast<std::uint32_t>(frame.event) != input.event ||
            !frame_ok(frame))
            return rejectValue("invalid capture projection");
        auto projected_frame = frame;
        if (!project_frame(projected_frame, input, parent.owner->window_input_demand))
            return rejectValue("capture bounds exceed GLSL range");
        if (parent.capture_lane && parent.capture_lane->guest.window()->has_stage)
            return rejectValue("capture projection already staged");
        if (!parent.capture_lane) {
            auto lane = std::make_unique<Impl>();
            lane->owner = parent.owner;
            lane->capture_parent = &parent;
            lane->capture_lane_role = true;
            const auto maximum = parent.owner->cpu_module->declared_max_memory_bytes();
            if (!maximum || *maximum > 16ULL * 1024 * 1024)
                return rejectValue("capture module memory is not bounded to 16 MiB");
            lane->gpu.asset_budget_bytes = *maximum;
            if (!lane->budget_fits(0, lane->gpu.asset_budget_bytes, 0))
                return rejectValue("shader instance exceeds its 128 MiB storage budget");
            if (!lane->guest.initialize_cpu(*lane->owner, lane->continuation, error)) return false;
            for (const auto indexValue : capture.history_parameters)
                lane->guest.state->values[indexValue] =
                    parent.owner->PACKAGE.parameters[indexValue].initial;
            parent.capture_lane = std::move(lane);
        }
        auto &lane = *parent.capture_lane;
        auto &cpu = *lane.guest.state;
        for (std::size_t i = 0; i < cpu.values.size(); ++i)
            if (std::ranges::find(capture.history_parameters, i) ==
                capture.history_parameters.end())
                cpu.values[i] = source.capture_model_values[i];
        if (auto started =
                cpu.instance.begin_tick(profile.fuel_per_quantum.value_or(wasm::FUEL_PER_TICK));
            !started) {
            error = "WASM capture tick: " + started.error();
            discard_capture();
            return false;
        }
        struct Call {
            Impl &lane;
            const HyprimateWindowObservationV1 &input;
            const WindowCaptureProjection &capture;
            HyprimateWindowPoseResultV1 pose{};
            std::string &error;
            std::uint64_t written = 0;
            bool result = false, rejected = false;
        } call{lane, input, capture, {}, error};
        const auto callback = [](void *opaque,
                                  wasm::Operation op,
                                  std::uint32_t slot,
                                  std::uint32_t,
                                  std::span<std::byte> data) -> std::int32_t {
            auto &c = *static_cast<Call *>(opaque);
            auto &values = c.lane.guest.state->values;
            const auto reject = [&](const char *message) {
                c.rejected = true;
                c.error = message;
                return -1;
            };
            switch (op) {
                case wasm::Operation::WindowObservation:
                    std::memcpy(data.data(), &c.input, sizeof c.input);
                    return 0;
                case wasm::Operation::Parameter: {
                    if (slot >= values.size())
                        return reject("capture parameter index out of range");
                    const auto wireValue = encode_window_parameter(values[slot]);
                    std::memcpy(data.data(), &wireValue, sizeof wireValue);
                    return 0;
                }
                case wasm::Operation::SetParameter: {
                    const auto &outputs =
                        c.lane.owner->PACKAGE
                            .passes[c.lane.owner->PACKAGE.window_lifecycle->project_pass()]
                            .cpu_parameters;
                    const auto historySlot = slot >= outputs.size() ? slot - outputs.size() : 0;
                    if (slot >= outputs.size() &&
                        historySlot >= c.capture.history_parameters.size())
                        return reject("undeclared capture parameter write");
                    const auto i = slot < outputs.size()
                                       ? outputs[slot]
                                       : c.capture.history_parameters[historySlot];
                    HyprimateParameterV1 wire{};
                    std::memcpy(&wire, data.data(), sizeof wire);
                    if (!decode_window_parameter(
                            wire, c.lane.owner->PACKAGE.parameters[i], values[i]))
                        return reject("invalid capture parameter value");
                    c.written |= std::uint64_t{1} << i;
                    return 0;
                }
                case wasm::Operation::WindowPoseResult:
                    if (c.result) return reject("duplicate capture pose");
                    std::memcpy(&c.pose, data.data(), sizeof c.pose);
                    c.result = true;
                    return 0;
                default:
                    return reject("operation unavailable to capture projection");
            }
        };
        const auto executed = cpu.instance.run_window(
            *parent.owner->capture_export_index, callback, &call, lane.guest.profile_statistics());
        std::uint64_t required = 0;
        if (profile.gpu_update) {
            if (!lane.gpu.capture_storage_allocated && profile.gpu_update->extent_parameters &&
                std::ranges::any_of(parent.owner->PACKAGE.textures,
                    [](const Texture &texture) { return texture.first_owner_extent; }))
                for (const auto indexValue2 : *profile.gpu_update->extent_parameters)
                    required |= std::uint64_t{1} << indexValue2;
            if (profile.gpu_update->run_parameter)
                required |= std::uint64_t{1} << *profile.gpu_update->run_parameter;
        }
        if (!executed || call.rejected || !call.result || !pose_ok(call.pose) ||
            (call.written & required) != required) {
            if (error.empty())
                error = executed ? "invalid capture projection result" : executed.error();
            discard_capture();
            return false;
        }
        if (!lane.stage_window_pose(input, projected_frame, call.pose, error)) {
            discard_capture();
            return false;
        }
        return true;
    }
    namespace {
        template <class Call>
        bool with_continuation_ingress(WindowState &window,
            ContinuationIngress &ingress,
            animation::PublicationKind kind,
            Call &&call,
            std::string &error) {
            if (window.continuation_ingress || ingress.count || !ingress.window ||
                !ingress.revision.value || !ingress.sample.model_frame ||
                !std::isfinite(ingress.progress) || ingress.progress < 0 || ingress.progress > 1)
                return fail(error, "invalid or reentrant continuation ingress");
            window.continuation_ingress = &ingress;
            window.continuation_kind = kind;
            bool success = false;
            const hyprimate::ScopeExit guard{[&]() noexcept {
                window.continuation_ingress = nullptr;
                if (!success)
                    while (ingress.count)
                        ingress.host.discard_staged(ingress.staged[--ingress.count]);
            }};
            success = call();
            return success;
        }
    }  // namespace
    bool Instance::observe_window_with_continuations(const HyprimateWindowObservationV1 &input,
        const Values &values,
        HyprimateWindowStepResultV1 &result,
        ContinuationIngress &ingress,
        std::string &error,
        std::uint32_t edge_sides,
        const HyprimateWindowOutputLayoutV1 *layout) {
        if (!m_impl || !m_impl->guest.window() || m_impl->owner->PACKAGE.continuations.empty() ||
            m_impl->owner->PACKAGE.window_lifecycle->worker_version)
            return fail(error, "no synchronous continuation producer");
        if (ingress.event_seed != input.event_seed)
            return fail(error, "continuation observation seed mismatch");
        const auto retained = m_impl;
        return with_continuation_ingress(
            *retained->guest.window(),
            ingress,
            animation::PublicationKind::ApprovedPrepaintObservation,
            [&] {
                return (layout ? observe_window_with_output_layout(
                                     input, values, result, error, *layout, edge_sides)
                               : observe_window(input, values, result, error, edge_sides)) &&
                       m_impl == retained && retained->owner->armed &&
                       !retained->transaction.faulted;
            },
            error);
    }
    bool Instance::project_window_with_continuations(const HyprimateWindowObservationV1 &input,
        const Frame &frame,
        ContinuationIngress &ingress,
        std::string &error) {
        if (!m_impl || !m_impl->guest.window() || m_impl->owner->PACKAGE.continuations.empty() ||
            m_impl->owner->PACKAGE.window_lifecycle->worker_version)
            return fail(error, "no synchronous continuation producer");
        if (ingress.event_seed != input.event_seed)
            return fail(error, "continuation projection seed mismatch");
        const auto retained = m_impl;
        return with_continuation_ingress(
            *retained->guest.window(),
            ingress,
            animation::PublicationKind::AcceptedOwnerDraw,
            [&] {
                return project_window(input, frame, error) && m_impl == retained &&
                       retained->owner->armed && !retained->transaction.faulted;
            },
            error);
    }

    WindowProjectStatus Instance::project_worker_window(
        const HyprimateWindowObservationV1 &input, const Frame &frame, std::string &error) {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window() || !m_impl->owner->PACKAGE.window_lifecycle->worker_version) {
            fail(error, "no usable worker window lifecycle instance");
            return WindowProjectStatus::Error;
        }
        auto &self = *m_impl;
        auto &w = *self.guest.window();
        auto &worker = *w.worker;
        const auto reject = [&](const char *message) {
            self.transaction.faulted = true;
            self.guest.cancel_window_worker();
            fail(error, message);
            return WindowProjectStatus::Error;
        };
        if (input.tick < w.accepted_tick || (w.projected && input.tick == w.accepted_tick)) {
            fail(error, "duplicate or older worker window projection");
            return WindowProjectStatus::Error;
        }
        auto observed = w.observation;
        observed.phase = HyprimateWindowProject;
        observed.delta_s = 0;
        std::copy(std::begin(input.body), std::end(input.body), std::begin(observed.body));
        std::copy(std::begin(input.capture), std::end(input.capture), std::begin(observed.capture));
        std::copy(
            std::begin(input.goal_body), std::end(input.goal_body), std::begin(observed.goal_body));
        std::copy(std::begin(input.rest_capture),
            std::end(input.rest_capture),
            std::begin(observed.rest_capture));
        std::copy(std::begin(input.screen), std::end(input.screen), std::begin(observed.screen));
        std::copy(
            std::begin(input.work_area), std::end(input.work_area), std::begin(observed.work_area));
        std::copy(std::begin(input.presented_body),
            std::end(input.presented_body),
            std::begin(observed.presented_body));
        std::copy(std::begin(input.previous_presented_body),
            std::end(input.previous_presented_body),
            std::begin(observed.previous_presented_body));
        if (!observation_ok(input, HyprimateWindowProject) || input.delta_s != 0 ||
            !w.accepted_tick || w.projected || std::memcmp(&input, &observed, sizeof input) != 0 ||
            !worker_key_ok(input,
                w.observation,
                self.owner->PACKAGE.window_lifecycle->normalized_worker(),
                self.owner->PACKAGE.window_lifecycle->worker_version == 3,
                input.event == HyprimateOpen) ||
            (input.event == HyprimateOpen &&
                (!same_box(input.capture, w.observation.rest_capture) ||
                    (worker.lease && !same_box(input.capture, worker.pending.capture)))) ||
            frame.tick != input.tick || static_cast<std::uint32_t>(frame.event) != input.event ||
            !frame_ok(frame) || frame.width != static_cast<float>(input.capture[2]) ||
            frame.height != static_cast<float>(input.capture[3]) ||
            frame.scale != static_cast<float>(input.scale))
            return reject("invalid or incompatible worker window projection");
        auto projected_frame = frame;
        if (!project_frame(projected_frame, input, self.owner->window_input_demand))
            return reject("window bounds exceed GLSL range");
        if (worker.lease && (!worker.lease.live() || worker.lease.failed()))
            return reject("worker window lease was revoked or execution failed");
        if ((input.event == HyprimateOpen || input.event == HyprimateClose) &&
            WorkerAdvanceBacklog::timed_out(input.event_elapsed_s, input.requested_duration_s)) {
            ++self.stats.worker_stretch_timeouts;
            std::fprintf(stderr,
                "[hyprimate] window worker reached stretch ceiling; completing %s\n",
                input.event == HyprimateOpen ? "Open" : "Close");
            worker.completed = true;
            worker.pending_authorization = false;
            worker.motion_backlog.clear();
            w.has_commit = false;
            worker.pin = {};
            worker.lease.cancel();
            return WindowProjectStatus::Complete;
        }
        w.projected = true;
        w.has_stage = false;
        worker.pending = input;
        worker.frame = projected_frame;
        worker.pending_authorization = true;
        // A new Close snapshot may only texture the old Open geometry at the
        // same capture extent. The guest's drawn checkpoint remains valid even
        // when there is no compatible old geometry to raster while Close waits.
        if (worker.closing_requested && w.has_commit &&
            (frame.width != w.committed.frame.width || frame.height != w.committed.frame.height ||
                frame.scale != w.committed.frame.scale))
            w.has_commit = false;
        const bool motion = input.event == HyprimateMove || input.event == HyprimateResize;
        // The committed pose is a fallback only while its own source frame is
        // still current for this capture. Open/Close and normalized-worker
        // geometry are never aged out here, and no handoff evidence is cleared.
        const bool committedCurrent = !motion ||
                                      self.owner->PACKAGE.window_lifecycle->normalized_worker() ||
                                      motion_pose_current(input.tick,
                                          w.committed.frame.tick,
                                          w.committed.frame.window_capture,
                                          input.capture,
                                          input.event == HyprimateResize);
        const auto cutoff = worker.lease ? worker.lease.sample_ready() : 0;
        auto selected = worker.lease && !worker.closing_requested ? worker.lease.select(cutoff)
                                                                  : wasm::WindowWorkerPool::Pin{};
        if (selected) {
            const auto serialValue = selected.serial();
            const auto &receipt = worker.receipts[serialValue % worker.receipts.size()];
            if (receipt.serial != serialValue)
                return reject("worker result has no authorized frame");
            if (serialValue > worker.seen_serial) {
                worker.seen_serial = serialValue;
                worker.progress = std::chrono::steady_clock::now();
            }
            if (selected.status() == wasm::WorkerStatus::Complete) {
                worker.completed = true;
                worker.pending_authorization = false;
                worker.motion_backlog.clear();
                w.has_commit = false;
                worker.pin = {};
                worker.lease.cancel();
                return WindowProjectStatus::Complete;
            }
            if (motion && !self.owner->PACKAGE.window_lifecycle->normalized_worker() &&
                !motion_pose_current(input.tick,
                    receipt.frame.tick,
                    receipt.frame.window_capture,
                    input.capture,
                    input.event == HyprimateResize))
                return w.has_commit && committedCurrent ? WindowProjectStatus::Committed
                                                        : WindowProjectStatus::Awaiting;
            if (input.event == HyprimateOpen) {
                // Skipped Open poses have no render commit. Release the publication
                // barrier without acknowledging a draw.
                const auto skip_open_publication = [&] {
                    if (worker.open_publish_serial && serialValue >= worker.open_publish_serial)
                        worker.open_publish_serial = 0;
                    return WindowProjectStatus::Awaiting;
                };
                if (selected.packet().pose.progress == 0) return skip_open_publication();
                worker.open_ready = true;
                if (!w.has_commit) {
                    const auto &package = self.owner->PACKAGE;
                    const auto &outputs =
                        package.passes[package.window_lifecycle->project_pass()].outputs;
                    bool indexed = false, empty = true;
                    for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
                        if (outputs[slot].kind == ResourceKind::MeshIndices) {
                            indexed = true;
                            empty &= selected.output(slot).empty();
                        }
                    }
                    if (indexed && empty) return skip_open_publication();
                }
            }
            if (serialValue != worker.committed_serial) {
                worker.pin = std::move(selected);
                if (!self.stage_window_pose(
                        input, receipt.frame, worker.pin.packet().pose, error)) {
                    self.guest.cancel_window_worker();
                    return WindowProjectStatus::Error;
                }
                return WindowProjectStatus::Staged;
            }
        }
        // Pose bounds, clip, and vertex streams share the same capture-local
        // coordinates. The independently authorized current source places them.
        if (w.has_commit && committedCurrent &&
            static_cast<std::uint32_t>(w.committed.frame.event) == input.event)
            return WindowProjectStatus::Committed;
        return WindowProjectStatus::Awaiting;
    }

    bool Instance::authorize_worker_window(std::uint64_t expected_tick,
        wasm::WindowWorkerPool &pool,
        std::string &error,
        std::uint64_t source_token,
        std::uint8_t source_declarations,
        bool *source_queued) {
        error.clear();
        if (source_queued) *source_queued = false;
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window() || !m_impl->owner->PACKAGE.window_lifecycle->worker_version)
            return fail(error, "no usable worker window lifecycle instance");
        auto &self = *m_impl;
        auto &w = *self.guest.window();
        auto &worker = *w.worker;
        const auto reject = [&](const char *message) {
            self.transaction.faulted = true;
            self.guest.cancel_window_worker();
            return fail(error, message);
        };
        if (expected_tick && worker.authorized_tick == expected_tick)
            return fail(error, "worker tick already authorized");
        if (!worker.pending_authorization || expected_tick != w.accepted_tick ||
            expected_tick != worker.pending.tick || worker.completed)
            return reject("stale worker authorization");
        if (worker.lease && !worker.lease.live()) return reject("worker lease revoked");
        worker.pending_authorization = false;
        const auto nowValue = std::chrono::steady_clock::now();
        if (worker.lease && (worker.lease.failed() ||
                                (!worker.closing_requested &&
                                    nowValue - worker.progress > std::chrono::milliseconds(250))))
            return reject("worker window made no progress or failed");
        const auto &profile = *self.owner->PACKAGE.window_lifecycle;
        const bool boundedMotion =
            profile.worker_version == 3 && profile.normalized_worker() &&
            self.owner->PACKAGE.continuations.empty() &&
            (worker.pending.event == HyprimateMove || worker.pending.event == HyprimateResize);
        constexpr double maxAdvanceSeconds = 0.05;
        if (!boundedMotion && profile.normalized_worker() &&
            w.observation.delta_s > maxAdvanceSeconds)
            return reject("worker ADVANCE exceeds maximum delta");
        if (!worker.lease) {
            std::array<HyprimateParameterV1, wasm::WINDOW_WORKER_MAX_PARAMETERS> parameters{};
            if (w.bank.size() > parameters.size())
                return reject("worker parameter bank exceeds limit");
            for (std::size_t i = 0; i < w.bank.size(); ++i)
                parameters[i] = encode_window_parameter(w.bank[i]);
            const auto &outputs = self.owner->PACKAGE.passes[profile.project_pass()].outputs;
            std::array<wasm::WorkerOutputSpec, wasm::WORKER_MAX_OUTPUTS> specs{};
            for (std::size_t i = 0; i < outputs.size(); ++i) {
                const auto ref = outputs[i];
                if (ref.kind == ResourceKind::MeshIndices) {
                    const auto &mesh = self.owner->PACKAGE.meshes[ref.index];
                    const auto &stream = *mesh.index_stream;
                    specs[i] = {stream.format == IndexFormat::U16 ? wasm::WorkerOutputFormat::U16
                                                                  : wasm::WorkerOutputFormat::U32,
                        static_cast<std::uint32_t>(stream.bytes()),
                        mesh.count};
                } else {
                    specs[i] = {wasm::WorkerOutputFormat::F32,
                        static_cast<std::uint32_t>(self.owner->PACKAGE.buffers[ref.index].bytes),
                        0};
                }
            }
            std::array<wasm::WorkerContinuationSpec, wasm::WORKER_MAX_CONTINUATIONS>
                continuation_specs{};
            const auto &continuations = self.owner->PACKAGE.continuations;
            for (std::size_t i = 0; i < continuations.size(); ++i) {
                const auto &limits = continuations[i].limits;
                continuation_specs[i] = {limits.stride, limits.packet_records, limits.packet_bytes};
            }
            auto lease = pool.admit(self.owner->cpu_module,
                {parameters.data(), w.bank.size()},
                {specs.data(), outputs.size()},
                profile.worker_fuel_per_quantum.value_or(
                    profile.fuel_per_quantum.value_or(wasm::FUEL_PER_TICK)),
                profile.handoff_bytes.value_or(0),
                w.incoming_handoff.bytes,
                profile.continue_open_to_close,
                w.incoming_handoff.serial,
                w.observation.event == HyprimateMove || w.observation.event == HyprimateResize ||
                    (profile.presentation_checkpoints && profile.handoff_bytes),
                profile.worker_obstacles ? &w.obstacles : nullptr,
                {continuation_specs.data(), continuations.size()});
            if (!lease) {
                self.transaction.faulted = true;
                return fail(error, "worker admission: " + std::string(lease.error()));
            }
            worker.lease = std::move(*lease);
            if (profile.presentation_checkpoints) worker.lease.set_presentation_serials(0, 0, 0);
            w.incoming_handoff = {};
            worker.progress = nowValue;
            HyprimateWindowWorkerJobV1 begin{};
            begin.op = HyprimateWindowWorkerBegin;
            begin.serial = ++worker.serial;
            begin.observation = worker.pending;
            if (profile.worker_version == 3) begin.observation.delta_s = 0;
            if (begin.observation.event == HyprimateMove &&
                (begin.observation.motion_flags & HyprimateWindowMotionSample)) {
                std::copy(std::begin(begin.observation.motion_from_body),
                    std::end(begin.observation.motion_from_body),
                    std::begin(begin.observation.body));
                std::copy(std::begin(begin.observation.motion_from_capture),
                    std::end(begin.observation.motion_from_capture),
                    std::begin(begin.observation.capture));
            }
            const auto offered = worker.lease.offer(begin);
            if (offered != wasm::WindowWorkerPool::Offer::Accepted)
                return reject("worker BEGIN offer failed");
            if (profile.worker_version == 2 &&
                hyprimate::diagnostics::window_resize_trace_enabled())
                std::fprintf(stderr,
                    "[hyprimate] window resize offer BEGIN tick=%llu serial=%llu\n",
                    static_cast<unsigned long long>(expected_tick),
                    static_cast<unsigned long long>(begin.serial));
            worker.receipts[begin.serial % worker.receipts.size()] = {begin.serial, worker.frame};
        }
        if (worker.closing_requested) {
            std::array<HyprimateParameterV1, wasm::WINDOW_WORKER_MAX_PARAMETERS> parameters{};
            if (w.bank.size() > parameters.size())
                return reject("worker parameter bank exceeds limit");
            for (std::size_t i = 0; i < w.bank.size(); ++i)
                parameters[i] = encode_window_parameter(w.bank[i]);
            HyprimateWindowWorkerJobV1 close{};
            close.op = HyprimateWindowWorkerAdvance;
            close.serial = ++worker.serial;
            close.observation = worker.pending;
            if (profile.worker_version == 3) close.observation.delta_s = 0;
            if (!worker.lease.continue_close(close,
                    {parameters.data(), w.bank.size()},
                    worker.accepted_serial,
                    profile.worker_obstacles ? &w.obstacles : nullptr))
                return reject("worker Open continuation failed");
            worker.receipts[close.serial % worker.receipts.size()] = {close.serial, worker.frame};
            worker.closing_requested = false;
            worker.open_preparation.reset();
            // The transition invocation is necessarily zero-delta. Keep this
            // Close observation's elapsed time for the following offers.
            worker.open_backlog = {};
            (void)worker.open_backlog.observe(w.observation.delta_s);
            worker.progress = nowValue;
            worker.authorized_tick = expected_tick;
            return true;
        }
        if (boundedMotion) {
            // Match the lane's additional Resize identity check before a
            // superseded observation can be dropped without reaching the lane.
            const bool validResizePrevious =
                worker.pending.event != HyprimateResize ||
                worker.pending.previous_event == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT ||
                worker.pending.previous_event == HyprimateResize;
            if (worker.motion_backlog.count && !validResizePrevious)
                return reject("invalid worker Resize previous event");

            using Offer = wasm::WindowWorkerPool::Offer;
            auto &backlog = worker.motion_backlog;
            const auto heldValue =
                worker.pending.flags & (HyprimateWindowMoveHeld | HyprimateWindowResizeHeld);
            const bool edge = heldValue != backlog.held;
            const bool sample = worker.pending.motion_flags & HyprimateWindowMotionSample;
            // A compositor hitch can exceed the lane's entire time budget.
            // Keep the latest endpoint, as under queue pressure, rather than
            // faulting the gesture or spending several jobs on the same sample.
            constexpr double coalescedSlice = 1.0 / 60.0;
            const double elapsed = w.observation.delta_s;
            const double advanceS = elapsed <= maxAdvanceSeconds ? elapsed : coalescedSlice;
            const auto defer = [&](WorkerWindowState::MotionAdvance &record) {
                record = {worker.pending, worker.frame, std::min(advanceS, coalescedSlice), edge};
            };
            const bool waiting = backlog.count != 0;
            bool retain_current = true;
            if (waiting && !edge) {
                auto &last = backlog.at(backlog.count - 1);
                if (!sample) {
                    // Stationary ticks must not erase an undelivered endpoint.
                    retain_current = false;
                } else if (!last.held_edge) {
                    defer(last);
                    retain_current = false;
                }
            }

            const auto *next = waiting ? &backlog.at(0) : nullptr;
            HyprimateWindowWorkerJobV1 advance{
                .op = HyprimateWindowWorkerAdvance,
                .reserved = 0,
                .serial = worker.serial + 1,
                .advance_s = next ? next->advance_s : advanceS,
                .observation = next ? next->observation : worker.pending,
            };
            if (profile.worker_version == 3) advance.observation.delta_s = 0;
            const auto offeredValue = worker.lease.offer(advance);
            if (offeredValue == Offer::Retired && !worker.lease.failed()) {
                // COMPLETE may have been published after project sampled its cutoff.
                backlog.clear();
                worker.authorized_tick = expected_tick;
                return true;
            }
            if (offeredValue == Offer::Accepted) {
                worker.serial = advance.serial;
                worker.receipts[advance.serial % worker.receipts.size()] = {
                    advance.serial, next ? next->frame : worker.frame};
                if (next)
                    backlog.pop();
                else
                    retain_current = false;
            } else if (offeredValue != Offer::Full && offeredValue != Offer::AdvanceLimit) {
                return reject("worker ADVANCE offer failed or exceeded queued motion limit");
            } else if (!validResizePrevious) {
                return reject("invalid worker Resize previous event");
            }
            if (retain_current) {
                if (backlog.count == backlog.records.size())
                    return reject("worker motion backlog cannot preserve gesture order");
                defer(backlog.at(backlog.count++));
            }
            backlog.held = heldValue;
            worker.authorized_tick = expected_tick;
            return true;
        }
        HyprimateWindowWorkerJobV1 advance{};
        advance.op = HyprimateWindowWorkerAdvance;
        advance.observation = worker.pending;
        if (profile.worker_version == 3) advance.observation.delta_s = 0;
        const bool open = worker.pending.event == HyprimateOpen;
        const bool closeValue = worker.pending.event == HyprimateClose;
        if (open || closeValue) {
            // Account each observation once, including while an offer is retried.
            const double dropped = worker.open_backlog.observe(w.observation.delta_s);
            if (dropped > 0) {
                self.stats.worker_dropped_seconds += dropped;
                ++self.stats.worker_overload_events;
                if (!worker.overload_reported) {
                    report_worker_overload();
                    worker.overload_reported = true;
                }
            }
        }
        if (profile.worker_version == 3 && open && !worker.open_ready && !worker.open_preparation &&
            worker.open_backlog.seconds > 0) {
            if (!worker.open_publish_serial ||
                worker.committed_serial >= worker.open_publish_serial) {
                std::array<HyprimateWindowWorkerJobV1, 24> batch;
                advance.advance_s = 0;
                for (std::size_t i = 0; i < batch.size(); ++i) {
                    advance.serial = worker.serial + i + 1;
                    batch[i] = advance;
                }
                const auto offered =
                    worker.lease.offer_batch(batch, {source_token, source_declarations}, true);
                if (source_queued && source_token && offered.accepted) *source_queued = true;
                if (offered.result == wasm::WindowWorkerPool::Offer::Retired &&
                    !worker.lease.failed()) {
                    worker.authorized_tick = expected_tick;
                    return true;
                }
                if (offered.result != wasm::WindowWorkerPool::Offer::Accepted &&
                    offered.result != wasm::WindowWorkerPool::Offer::Full &&
                    offered.result != wasm::WindowWorkerPool::Offer::AdvanceLimit)
                    return reject("worker Open preparation batch offer failed");
                for (std::size_t i = 0; i < offered.accepted; ++i) {
                    worker.serial = batch[i].serial;
                    worker.receipts[worker.serial % worker.receipts.size()] = {
                        worker.serial, worker.frame};
                }
                if (offered.accepted) {
                    worker.open_publish_serial = batch[offered.accepted - 1].serial;
                }
            }
        } else if ((closeValue || (open && worker.open_ready)) && !worker.open_preparation) {
            const bool v3 = profile.worker_version == 3;
            const double slice_limit =
                (v3 && worker.pending.requested_duration_s > 0)
                    ? std::clamp(
                          (1.0 / 120.0) * (worker.pending.requested_duration_s / 1.4), 0.001, 0.05)
                    : WorkerAdvanceBacklog::SLICE;
            const double min_tail = v3 ? std::min(0.0005, slice_limit * 0.25) : 1e-12;
            std::array<HyprimateWindowWorkerJobV1, 12> batch;
            std::size_t count = 0;
            double remaining = worker.open_backlog.seconds;
            do {
                advance.serial = worker.serial + count + 1;
                advance.advance_s = std::min(remaining, slice_limit);
                batch[count++] = advance;
                remaining = std::max(0.0, remaining - advance.advance_s);
                if (remaining < 1e-12) remaining = 0;
            } while (remaining >= min_tail && count < batch.size());
            const bool publish_batch =
                !open || !worker.open_publish_serial ||
                worker.committed_serial >= worker.open_publish_serial ||
                (worker.pin && worker.pin.serial() >= worker.open_publish_serial &&
                    w.accepted_tick == expected_tick);
            const auto offeredValue3 = worker.lease.offer_batch({batch.data(), count},
                publish_batch ? wasm::WorkerSourceReservation{source_token, source_declarations}
                              : wasm::WorkerSourceReservation{},
                publish_batch);
            if (source_queued && source_token && publish_batch && offeredValue3.accepted)
                *source_queued = true;
            if (offeredValue3.result == wasm::WindowWorkerPool::Offer::Retired &&
                !worker.lease.failed()) {
                worker.authorized_tick = expected_tick;
                return true;
            }
            if (offeredValue3.result != wasm::WindowWorkerPool::Offer::Accepted &&
                offeredValue3.result != wasm::WindowWorkerPool::Offer::Full &&
                offeredValue3.result != wasm::WindowWorkerPool::Offer::AdvanceLimit)
                return reject("worker Open batch offer failed");
            for (std::size_t i = 0; i < offeredValue3.accepted; ++i) {
                worker.serial = batch[i].serial;
                worker.receipts[worker.serial % worker.receipts.size()] = {
                    worker.serial, worker.frame};
                worker.open_backlog.accepted(batch[i].advance_s);
            }
            if (open && publish_batch && offeredValue3.accepted) {
                worker.open_publish_serial = batch[offeredValue3.accepted - 1].serial;
            }
            if (worker.open_backlog.seconds < 1e-12) worker.open_backlog.seconds = 0;
#ifdef HYPRIMATE_WORKER_TIMING_TRACE
            static const bool trace_timing =
                std::getenv("HYPRIMATE_WORKER_TIMING_TRACE") != nullptr;
            if (trace_timing) {
                double accepted = 0;
                for (std::size_t i = 0; i < offeredValue3.accepted; ++i)
                    accepted += batch[i].advance_s;
                std::fprintf(stderr,
                    "[hyprimate] worker-advance tick=%llu elapsed=%.9g accepted=%.9g debt=%.9g "
                    "jobs=%zu requested=%zu result=%u source=%llu\n",
                    static_cast<unsigned long long>(expected_tick),
                    w.observation.delta_s,
                    accepted,
                    worker.open_backlog.seconds,
                    offeredValue3.accepted,
                    count,
                    static_cast<unsigned>(offeredValue3.result),
                    static_cast<unsigned long long>(source_token));
            }
#endif
        } else {
            advance.serial = worker.serial + 1;
            if (open && !worker.open_preparation)
                worker.open_preparation.emplace(worker.pending,
                    worker.frame,
                    std::min(worker.open_backlog.seconds, WorkerAdvanceBacklog::PREPARATION_SLICE));
            if (worker.open_preparation) {
                advance.observation = worker.open_preparation->observation;
                advance.advance_s = worker.open_preparation->advance_s;
            } else {
                advance.advance_s = std::min(w.observation.delta_s, 0.05);
            }
            const bool sameSample =
                !worker.open_preparation ||
                worker.open_preparation->observation.tick == worker.pending.tick;
            const auto offeredValue2 = worker.lease.offer(advance,
                true,
                sameSample ? wasm::WorkerSourceReservation{source_token, source_declarations}
                           : wasm::WorkerSourceReservation{});
            if (source_queued && source_token && sameSample &&
                offeredValue2 == wasm::WindowWorkerPool::Offer::Accepted)
                *source_queued = true;
            if (offeredValue2 == wasm::WindowWorkerPool::Offer::Retired && !worker.lease.failed()) {
                worker.authorized_tick = expected_tick;
                return true;
            }
            if ((open || closeValue) &&
                (offeredValue2 == wasm::WindowWorkerPool::Offer::Full ||
                    offeredValue2 == wasm::WindowWorkerPool::Offer::AdvanceLimit)) {
                worker.authorized_tick = expected_tick;
                return true;
            }
            if (offeredValue2 != wasm::WindowWorkerPool::Offer::Accepted)
                return reject("worker ADVANCE offer failed or exceeded queued motion limit");
            worker.serial = advance.serial;
            if (worker.open_preparation) {
                worker.receipts[advance.serial % worker.receipts.size()] = {
                    advance.serial, worker.open_preparation->frame};
                worker.open_backlog.accepted(advance.advance_s);
                worker.open_preparation.reset();
            } else {
                worker.receipts[advance.serial % worker.receipts.size()] = {
                    advance.serial, worker.frame};
            }
        }
        worker.authorized_tick = expected_tick;
        return true;
    }

    bool Instance::Impl::WasmExecutionUnit::window_worker_owner_authorized(
        const WindowLifecycle &profile, std::uint64_t expected_tick) const noexcept {
        if (!profile.worker_version) return true;
        const auto &w = *state->window;
        return w.worker && w.worker->authorized_tick == expected_tick &&
               w.accepted_tick == expected_tick && w.worker->lease.live() &&
               !w.worker->lease.failed();
    }
    bool Instance::stage_worker_continuations(ContinuationIngress &ingress, std::string &error) {
        error.clear();
        if (!m_impl || m_impl->transaction.faulted || !m_impl->owner->armed ||
            !m_impl->guest.window() || !m_impl->guest.window()->worker ||
            m_impl->owner->PACKAGE.continuations.empty() || ingress.count || !ingress.window ||
            !ingress.sample.model_frame || !std::isfinite(ingress.progress) ||
            ingress.progress < 0 || ingress.progress > 1)
            return fail(error, "invalid worker continuation ingress");
        const auto retained = m_impl;
        auto &self = *retained;
        auto &window = *self.guest.window();
        auto &worker = *window.worker;
        if (!window.has_stage || !worker.pin ||
            !self.guest.window_worker_owner_authorized(
                *self.owner->PACKAGE.window_lifecycle, window.accepted_tick))
            return fail(error, "worker continuation has no live selected authorization");
        const auto token = worker.pin.packet().source_token;
        const auto claim =
            token ? ingress.host.take_worker_sample(ingress.handle, token, ingress.sample)
                  : std::nullopt;
        if (claim) {
            ingress.producer = claim->reservation.producer;
            ingress.revision = claim->reservation.revision;
            ingress.sample = claim->sample;
            ingress.window = claim->window;
            ingress.progress = claim->progress;
            ingress.event_seed = claim->event_seed;
            ingress.reserved_declarations = claim->reservation.declarations;
            ingress.source_token = token;
        } else {
            ingress.reserved_declarations = 0;
        }
        struct Adoption {
            ContinuationIngress &ingress;
            std::uint8_t declaration;
            std::shared_ptr<animation::PublicationReceipt> receipt;
            std::uint64_t correlation;
            bool reserved;
        };
        const auto adopt = [](void *opaque,
                               std::uint16_t count,
                               animation::ReservedBlock &&input,
                               animation::ReservedBlock &recycled) noexcept {
            auto &call = *static_cast<Adoption *>(opaque);
            auto &ingress = call.ingress;
            if (!call.reserved) {
                recycled = std::move(input);
                call.receipt->finish(call.correlation, animation::PublicationResult::Rejected);
                return true;
            }
            auto staged = ingress.host.adopt_staged(ingress.handle,
                ingress.producer,
                call.declaration,
                ingress.revision,
                ingress.sample,
                count,
                std::move(input),
                recycled,
                ingress.window,
                ingress.progress,
                ingress.source_token);
            if (!staged) {
                if (!call.correlation) return false;
                call.receipt->finish(call.correlation, animation::PublicationResult::Rejected);
                return true;
            }
            if (call.correlation &&
                !ingress.host.bind_publication_receipt(*staged, call.receipt, call.correlation)) {
                ingress.host.discard_staged(*staged);
                call.receipt->finish(call.correlation, animation::PublicationResult::Rejected);
                return true;
            }
            ingress.staged[ingress.count++] = *staged;
            return true;
        };
        for (std::size_t i = 0; i < self.owner->PACKAGE.continuations.size(); ++i) {
            if (!worker.pin.packet().continuations[i].bytes) continue;
            if ((i >= 8 || !(ingress.reserved_declarations & (1U << i))) &&
                !worker.pin.packet().continuations[i].correlation)
                continue;
            if (ingress.count >= ingress.staged.size()) {
                error = "worker continuation result capacity exceeded";
                break;
            }
            Adoption call{ingress,
                static_cast<std::uint8_t>(i),
                worker.lease.publication_receipt(i),
                worker.pin.packet().continuations[i].correlation,
                i < 8 && bool(ingress.reserved_declarations & (1U << i))};
            if (!worker.lease.exchange_continuation(worker.pin, i, adopt, &call) ||
                m_impl != retained || !self.owner->armed || self.transaction.faulted) {
                error = "worker continuation exchange rejected";
                break;
            }
        }
        if (token) ingress.host.cancel_worker_sample(ingress.handle, token);
        if (!error.empty()) {
            while (ingress.count) ingress.host.discard_staged(ingress.staged[--ingress.count]);
            self.transaction.faulted = true;
            self.guest.cancel_window_worker();
            return false;
        }
        return true;
    }

    void Instance::Impl::WasmExecutionUnit::commit_window_worker(
        const WindowLifecycle &profile) noexcept {
        // This consumes the selected packet after a private scratch raster.
        // Scene acceptance is a separate, explicit serial gate.
        if (!profile.worker_version) return;
        auto &worker = *state->window->worker;
        if (!worker.pin) return;
        worker.committed_serial = worker.pin.serial();
        if (state->window->staged.frame.event == Event::Close) {
            worker.candidate = {};
            worker.checkpoint = {};
            worker.restore_checkpoint = false;
        }
        if (profile.presentation_checkpoints) {
            // A private owner raster may never qualify for a presentation
            // receipt. Keep every still-selectable checkpoint, but allow the
            // guest to discard older scratch-only draws even before the host
            // admits this draw to the presentation tracker.
            const auto *confirmed = worker.presentation.select_continuation();
            const auto floor = worker.presentation.retain_from_serial();
            worker.lease.set_presentation_serials(confirmed ? confirmed->serial : 0,
                0,
                floor ? std::min(floor, worker.committed_serial) : worker.committed_serial);
        }
        worker.pin = {};
        worker.lease.acknowledge(worker.committed_serial);
    }

    void Instance::Impl::WasmExecutionUnit::cancel_window_worker() noexcept {
        if (!state || !state->window || !state->window->worker) return;
        state->window->staged_handoff = {};
        state->window->committed_handoff = {};
        state->window->scene_handoff = {};
        state->window->incoming_handoff = {};
        state->window->handoff_receipts = {};
        auto &worker = *state->window->worker;
        worker.pending_authorization = false;
        worker.authorized_tick = 0;
        worker.open_publish_serial = 0;
        worker.motion_backlog.clear();
        worker.pin = {};
        worker.candidate = {};
        worker.checkpoint = {};
        worker.lease.cancel();
    }

    void Instance::Impl::WasmExecutionUnit::promote_window(
        const Program::Impl &program, GpuResourceStore &gpu) {
        if (!window() || !window()->has_stage) return;
        auto &w = *window();
        if (w.worker) {
            for (std::size_t i = 0; i < program.PACKAGE.meshes.size(); ++i)
                if (program.PACKAGE.meshes[i].index_stream)
                    gpu.vaos[i].index_count = w.staged_index_counts[i];
        }
        w.promote_staged();
        if (w.worker && w.worker->pin) {
            const auto handoffValue = w.worker->pin.handoff();
            try {
                if (w.committed_handoff.serial > w.worker->accepted_serial) {
                    w.handoff_receipts[w.next_handoff_receipt].handoff =
                        std::move(w.committed_handoff);
                    w.next_handoff_receipt =
                        (w.next_handoff_receipt + 1) % w.handoff_receipts.size();
                } else
                    w.committed_handoff = {};
                w.committed_handoff.bytes.assign(handoffValue.begin(), handoffValue.end());
                w.committed_handoff.serial = handoffValue.empty() ? 0 : w.worker->pin.serial();
            } catch (...) {
                w.committed_handoff = {};
            }
        } else {
            std::swap(w.committed_handoff, w.staged_handoff);
        }
        commit_window_worker(*program.PACKAGE.window_lifecycle);
    }

    // Direct planner overloads: each typed window request calls exactly its
    // own admission function. No dispatch on other routes, no request view.
    bool Instance::Impl::WindowRoutePlanner::plan(
        const gles_detail::LifecycleRequest &request, WindowState *window_state) {
        if (!window_state) return fail(error, "invalid window draw mode or receipt");
        return admit_owner_replay(
            *window_state, target, request.execution, request.mode, request.expected_tick);
    }

    bool Instance::Impl::WindowRoutePlanner::plan(
        const gles_detail::CaptureRequest &request, WindowState *window_state) {
        (void)request;
        if (!window_state) return fail(error, "invalid staged capture draw");
        return admit_capture(*window_state, target);
    }

#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    bool Instance::Impl::WindowRoutePlanner::plan(
        const gles_detail::DiagnosticSolverRequest &request, WindowState *window_state) {
        if (!window_state) return fail(error, "invalid diagnostic staged draw");
        return admit_diagnostic_solver(*window_state, target, request.expected_tick);
    }
#endif

    bool Instance::Impl::WindowRoutePlanner::admit_diagnostic_solver(
        WindowState &window, const Target &target, std::uint64_t expected_tick) {
        if (!window.has_stage || window.staged.tick != expected_tick || target.blur_mask ||
            target.private_clip.has_value() !=
                ((window.staged.pose.flags & HyprimateWindowClipPresent) != 0))
            return fail(error, "invalid diagnostic staged draw");
        route.step_window_update = true;
        route.pose_source = WindowRoute::PoseSource::Staged;
        route.pose = &window.staged;
        return true;
    }

    bool Instance::Impl::WindowRoutePlanner::admit_capture(
        WindowState &window, const Target &target) {
        if (!window.has_stage || target.blur_mask)
            return fail(error, "invalid staged capture draw");
        const auto &receipt = window.staged;
        if (target.private_clip.has_value() !=
            ((receipt.pose.flags & HyprimateWindowClipPresent) != 0))
            return fail(error, "window target clip does not match its capture pose");
        const auto &gpu = impl.owner->PACKAGE.window_lifecycle->gpu_update;
        route.step_window_update =
            !gpu || !gpu->run_parameter || window.staged_values[*gpu->run_parameter].integer != 0;
        route.pose_source = WindowRoute::PoseSource::Staged;
        route.pose = &receipt;
        return true;
    }

    bool Instance::Impl::WindowRoutePlanner::admit_owner_replay(WindowState &window,
        const Target &target,
        const gles_detail::RenderExecutionContext &execution,
        WindowDrawMode mode,
        std::uint64_t expected_tick) {
        const auto &profile = *impl.owner->PACKAGE.window_lifecycle;
        if (!expected_tick || (mode != WindowDrawMode::Owner && mode != WindowDrawMode::Replay))
            return fail(error, "invalid window draw mode or receipt");
        const bool normalized = profile.normalized_worker();
        if (normalized && ((mode != WindowDrawMode::Owner && !execution.pair_replay_active()) ||
                              !impl.guest.window_worker_owner_authorized(profile, expected_tick)))
            return fail(error, "normalized worker requires a current owner authorization");
        if (const auto &worker = window.worker;
            worker &&
            (worker->completed || worker->closing_requested || !worker->lease.live() ||
                worker->lease.failed() ||
                (window.observation.event == HyprimateClose &&
                    !impl.guest.window_worker_owner_authorized(profile, window.accepted_tick))))
            return fail(error, "worker window render lease is not authorized");
        if ((mode == WindowDrawMode::Owner || execution.pair_replay_staged()) && window.has_stage &&
            window.staged.tick == expected_tick) {
            if (mode == WindowDrawMode::Owner &&
                !impl.guest.window_worker_owner_authorized(profile, expected_tick))
                return fail(error, "worker window owner receipt has not been authorized");
            route.promote = mode == WindowDrawMode::Owner;
        } else if (!window.has_commit || (!normalized && window.committed.tick != expected_tick) ||
                   (mode == WindowDrawMode::Owner && window.has_stage &&
                       !execution.pair_replay_staged())) {
            return fail(error, "window draw receipt is stale");
        }
        const bool stagedReceipt = route.promote || execution.pair_replay_staged();
        const auto &receipt = stagedReceipt ? window.staged : window.committed;
        if (target.blur_mask && receipt.frame.event == Event::Close &&
            profile.close_blur == WindowCloseBlur::NativeUnwarped)
            return fail(error, "native unwarped close does not replay a posed blur mask");
        if (target.private_clip.has_value() !=
            ((receipt.pose.flags & HyprimateWindowClipPresent) != 0))
            return fail(error, "window target clip does not match its receipt");
        if (route.promote) {
            const auto &gpu = profile.gpu_update;
            route.step_window_update = !profile.worker_version &&
                                       (!gpu || !gpu->run_parameter ||
                                           window.staged_values[*gpu->run_parameter].integer != 0);
        }
        route.pose_source =
            stagedReceipt ? WindowRoute::PoseSource::Staged : WindowRoute::PoseSource::Committed;
        route.pose = &receipt;
        return true;
    }

    namespace {
        // Typed preparation for one window pair: the pose pinned across the
        // first (color) and matte draws, the derived matte target/source,
        // and both draws' execution contexts. Planning performs no GPU
        // draws; render_window_pair executes the plan via the single
        // render_window_with_context path.
        struct WindowPairPlan {
            const WindowPose *pose = nullptr;
            bool owner = false;
            Target mask{};
            Source mask_source{};
            gles_detail::RenderExecutionContext first;
            gles_detail::RenderExecutionContext matte;
            std::uint64_t uploaded_before = 0;

            bool matte_failure_faults(std::uint64_t uploaded_after) const noexcept {
                return owner && (first.pair_stateful_update || uploaded_after != uploaded_before);
            }
        };

        bool plan_window_pair(const Package &package,
            const WindowPose &pose,
            bool staged,
            WindowDrawMode mode,
            std::uint64_t expected_tick,
            const Source &source,
            const Target &color,
            const WindowMatteTarget &matte,
            std::uint64_t uploaded_before,
            WindowPairPlan &plan,
            std::string &error) {
            const auto &profile = *package.window_lifecycle;
            if (pose.tick != expected_tick &&
                (staged || mode != WindowDrawMode::Owner || !profile.normalized_worker()))
                return fail(error, "window pair has no exact selected pose");
            const bool closing = pose.frame.event == Event::Close;
            if (!package.blur_mask ||
                (closing &&
                    profile.close_blur.value_or(WindowCloseBlur::Posed) != WindowCloseBlur::Posed))
                return fail(error, "selected window pose does not support a posed matte");
            const bool shapeValue =
                closing ||
                profile.blur_source.value_or(WindowBlurSource::Shape) == WindowBlurSource::Shape;
            if ((closing && source.snapshot_sampling) || shapeValue != (matte.shape != nullptr) ||
                !matte.framebuffer || !matte.texture || matte.framebuffer == color.framebuffer ||
                matte.texture == color.texture || matte.texture == source.texture ||
                (matte.shape &&
                    (matte.shape->texture == color.texture ||
                        matte.shape->texture == source.texture ||
                        matte.shape->width != source.width ||
                        matte.shape->height != source.height || matte.shape->uv != source.uv ||
                        matte.shape->snapshot_sampling != source.snapshot_sampling)))
                return fail(error, "invalid private window matte lease");

            plan.pose = &pose;
            plan.owner = mode == WindowDrawMode::Owner;
            plan.mask = color;
            plan.mask.framebuffer = matte.framebuffer;
            plan.mask.texture = matte.texture;
            plan.mask.blur_mask = true;
            plan.mask.submitted = nullptr;
            plan.mask_source = source;
            plan.mask_source.lower_scene = 0;
            if (shapeValue) {
                // Change only the primary sampler to the host pre-approved shape.
                // Do not lend the lower-scene image to the matte.
                plan.mask_source.texture = matte.shape->texture;
                plan.mask_source.snapshot_sampling = matte.shape->snapshot_sampling;
            }
            plan.first = gles_detail::RenderExecutionContext::pair_first(plan.owner);
            plan.matte = gles_detail::RenderExecutionContext::pair_matte(staged, plan.owner);
            plan.uploaded_before = uploaded_before;
            return true;
        }
    }  // namespace

    bool Instance::render_window_pair(const Source &source,
        const Target &color,
        WindowDrawMode mode,
        std::uint64_t expected_tick,
        const WindowMatteTarget *matte,
        std::string &error) {
        if (color.blur_mask) return fail(error, "window pair requires a color target");
        if (!matte) return render_window(source, color, mode, expected_tick, error);

        const auto *staged =
            mode == WindowDrawMode::Owner ? window_pose(WindowPoseSelection::Staged) : nullptr;
        const auto *pose = staged ? staged : window_pose(WindowPoseSelection::Committed);
        if (!pose) return fail(error, "window pair has no selected pose");
        // Pin the first->matte pose before either draw: the matte replays
        // this exact receipt and never re-selects or re-steps the guest.
        WindowPairPlan plan;
        if (!plan_window_pair(m_impl->owner->PACKAGE,
                *pose,
                staged != nullptr,
                mode,
                expected_tick,
                source,
                color,
                *matte,
                m_impl->stats.upload_bytes,
                plan,
                error))
            return false;
        if (!render_window_with_context(source,
                color,
                gles_detail::LifecycleRequest{mode, expected_tick, plan.first},
                error))
            return false;
        const bool matteRendered = render_window_with_context(plan.mask_source,
            plan.mask,
            gles_detail::LifecycleRequest{WindowDrawMode::Replay, expected_tick, plan.matte},
            error);
        if (!matteRendered) {
            // Staged uploads reuse the committed buffers; they cannot be exposed
            // as the old pose after a failed matte. Fault rather than copy them.
            if (plan.matte_failure_faults(m_impl->stats.upload_bytes)) {
                m_impl->transaction.faulted = true;
                m_impl->guest.cancel_window_worker();
            }
            return false;
        }
        if (plan.owner) {
            m_impl->guest.promote_window(*m_impl->owner, m_impl->gpu);
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            if (m_impl->owner->PACKAGE.window_lifecycle->worker_version)
                diagnostics::worker_receipt::stage(
                    static_cast<std::uint32_t>(plan.pose->frame.event),
                    window_worker_serial(false),
                    expected_tick);
#endif
        }
        return true;
    }

    WindowHandoff Instance::retire_window_worker_for_close(std::uint64_t accepted_serial) noexcept {
        // A retained Impl can be executing a host continuation callback with
        // live borrows into the CPU state that retirement would destroy.
        if (!accepted_serial || !m_impl || m_impl.use_count() != 1 || !m_impl->gpu.armed ||
            !m_impl->owner->armed || m_impl->transaction.faulted || !m_impl->guest.window())
            return {};
        auto &instance = *m_impl;
        const auto &program = *instance.owner;
        const auto &package = program.PACKAGE;
        const auto &profile = *package.window_lifecycle;
        auto &window = *instance.guest.window();
        const auto &worker = window.worker;
        const auto eventValue = window.committed.frame.event;
        if (profile.worker_version != 3 || !profile.handoff_bytes || !window.has_commit ||
            (eventValue != Event::Move && eventValue != Event::Resize) || !worker ||
            worker->completed || worker->closing_requested || !worker->lease.live() ||
            worker->lease.failed() || worker->committed_serial != accepted_serial ||
            worker->accepted_serial != accepted_serial ||
            window.committed_handoff.serial != accepted_serial ||
            window.committed_handoff.bytes.size() != *profile.handoff_bytes)
            return {};

        // No prior source pixels may survive in this instance. A single native
        // pass to the borrowed target leaves only CPU-authored mesh/block data
        // and immutable package assets; no private color/depth or compute state.
        const auto raster = profile.raster_begin();
        if (package.passes.size() != raster + 1 || program.compute_device || program.has_feedback ||
            program.uses_destination ||
            std::ranges::any_of(
                package.textures, [](const Texture &texture) { return texture.image.empty(); }))
            return {};
        const auto &pass = package.passes[raster];
        if (pass.phase != Phase::Render || !pass.cpu.empty() || pass.compute ||
            !pass.kernel.empty() || pass.transform_feedback || pass.iterations != 1 ||
            pass.depth_test != DepthTest::Disabled ||
            pass.workspace_items != WorkspaceItems::None || pass.outputs.size() != 1 ||
            pass.outputs.front().kind != ResourceKind::Output)
            return {};

        auto handoff = std::move(window.committed_handoff);
        instance.guest.cancel_window_worker();
        instance.retired_window.emplace(Impl::RetiredWindowRaster{
            accepted_serial, window.committed, std::move(window.committed_values)});
        instance.guest.state.reset();
        return handoff;
    }

    bool Instance::Impl::stage_window_pose(const HyprimateWindowObservationV1 &input,
        const Frame &frame,
        const HyprimateWindowPoseResultV1 &pose,
        std::string &error) {
        auto &self = *this;
        auto &w = *guest.window();
        const auto &package = owner->PACKAGE;
        const auto &profile = *package.window_lifecycle;
        const auto &outputs = package.passes[profile.project_pass()].outputs;
        if (profile.normalized_worker() && pose.flags) {
            self.transaction.faulted = true;
            return fail(error, "normalized worker cannot clip its pose");
        }
        const bool workerValue = profile.worker_version.has_value();
        if (!pose_ok(pose) ||
            (workerValue &&
                (!w.worker->pin || w.worker->pin.packet().output_count != outputs.size()))) {
            self.transaction.faulted = true;
            return fail(error, "invalid window pose result");
        }
        if (workerValue && (pose.flags & HyprimateWindowClipPresent))
            ++self.stats.worker_clipped_poses;
        std::array<std::uint64_t, MAX_BUFFERS> required{};
        std::array<bool, MAX_BUFFERS> indexed_worker_vertices{};
        std::array<unsigned, MAX_MESHES> index_counts{};
        std::array<std::uint32_t, MAX_MESHES> max_indices{};
        if (workerValue) {
            const auto &packet = w.worker->pin.packet();
            for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
                const auto ref = outputs[slot];
                if (ref.kind != ResourceKind::MeshIndices) continue;
                const auto &mesh = package.meshes[ref.index];
                const auto bytesValue = w.worker->pin.output(slot).size();
                const auto width = mesh.index_stream->element_bytes();
                if (bytesValue > mesh.index_stream->bytes() || bytesValue % width ||
                    (bytesValue && packet.outputs[slot].max_index >= mesh.count)) {
                    self.transaction.faulted = true;
                    return fail(error, "invalid staged mesh index output");
                }
                index_counts[ref.index] = static_cast<unsigned>(bytesValue / width);
                max_indices[ref.index] = packet.outputs[slot].max_index;
            }
        }
        for (std::size_t i = profile.raster_begin(); i < package.passes.size(); ++i) {
            const auto &pass = package.passes[i];
            if (pass.phase != Phase::Render) continue;
            const auto &compiled = self.owner->passes[i];
            if (const auto *mesh = pass_mesh(package, pass)) {
                const auto capacityValue = mesh->index_stream ? mesh->index_stream->capacity
                                           : mesh->indices.empty()
                                               ? mesh->count
                                               : static_cast<unsigned>(mesh->indices.size());
                const auto countValue =
                    mesh->index_stream && workerValue ? index_counts[pass.mesh]
                    : mesh->draw_count_parameter < 0
                        ? capacityValue
                        : static_cast<unsigned>(
                              self.guest.state->values[mesh->draw_count_parameter].integer);
                const auto instancesValue =
                    mesh->draw_instances_parameter < 0
                        ? mesh->instances
                        : static_cast<unsigned>(
                              self.guest.state->values[mesh->draw_instances_parameter].integer);
                if (countValue > capacityValue || instancesValue > mesh->instances ||
                    (mesh->draw_count_parameter >= 0 && countValue &&
                        (mesh->indices.empty()
                                ? mesh->primitive != Primitive::Triangles || countValue % 3 != 0
                                : countValue != capacityValue &&
                                      (mesh->primitive != Primitive::Triangles ||
                                          countValue % 3 != 0)))) {
                    self.transaction.faulted = true;
                    return fail(error, "invalid window mesh draw count");
                }
                const bool hasDraw = countValue && instancesValue;
                const bool v3Indexed =
                    profile.worker_version == 3 && mesh->index_stream.has_value();
                if (!hasDraw && !v3Indexed) continue;
                for (const auto &attr : mesh->attributes) {
                    if (!(compiled.active_attributes & (std::uint32_t{1} << attr.location)))
                        continue;
                    if (v3Indexed && !attr.divisor)
                        indexed_worker_vertices[attr.buffer.index] = true;
                    if (!hasDraw) continue;
                    const auto last =
                        attr.divisor                        ? (instancesValue - 1) / attr.divisor
                        : mesh->index_stream && workerValue ? max_indices[pass.mesh]
                        : mesh->indices.empty()             ? countValue - 1
                        : mesh->draw_count_parameter >= 0
                            ? self.owner->prefix_max_indices[pass.mesh][countValue - 1]
                            : self.owner->max_indices[pass.mesh];
                    const auto end = std::uint64_t{attr.offset} +
                                     std::uint64_t{last} * attr.stride +
                                     std::uint64_t{attr.components} * sizeof(float);
                    auto &bytes = required[attr.buffer.index];
                    bytes = std::max(bytes, end);
                }
                if (!hasDraw) continue;  // No vertex or uniform-block reads.
            }
            // Reflected std140 block sizes include padding, all of which must be
            // staged as finite float lanes before this render can read the buffer.
            for (unsigned j = 0; j < compiled.block_count; ++j) {
                const auto &block = compiled.blocks[j];
                auto &bytes = required[block.buffer.index];
                bytes = std::max(bytes, static_cast<std::uint64_t>(block.bytes));
            }
        }
        const auto finite =
            [](void *, std::span<const std::byte> bytes) -> std::expected<void, std::string> {
            for (std::size_t at = 0; at < bytes.size(); at += sizeof(float)) {
                float value = 0.0F;
                std::memcpy(&value, bytes.data() + at, sizeof value);
                if (!std::isfinite(value)) return std::unexpected("nonfinite staged float data");
            }
            return {};
        };
        for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
            if (outputs[slot].kind == ResourceKind::MeshIndices) continue;
            const auto range = w.ranges[slot];
            const auto bytesValue2 =
                workerValue ? w.worker->pin.output(slot) : std::span<const std::byte>{};
            const auto sizeValue = workerValue ? bytesValue2.size() : range.bytes;
            const bool excessCoverage =
                profile.normalized_worker() || indexed_worker_vertices[outputs[slot].index];
            if ((excessCoverage ? sizeValue < required[outputs[slot].index]
                                : required[outputs[slot].index] != sizeValue) ||
                (!workerValue && !range.bytes && range.offset)) {
                self.transaction.faulted = true;
                return fail(error, "staged output does not match active mesh and block coverage");
            }
            if (!workerValue) {
                if (const auto checked = self.guest.state->instance.with_read_range(
                        range.offset, range.bytes, finite, nullptr);
                    !checked) {
                    self.transaction.faulted = true;
                    return fail(error, "invalid staged output: " + checked.error());
                }
            }
        }
        w.publish_staged(input.tick,
            pose,
            frame,
            {input.capture[2] * input.scale, input.capture[3] * input.scale},
            self.guest.state->values,
            index_counts,
            workerValue);
        ++self.stats.update_passes;
        return true;
    }

    bool Instance::Impl::WasmExecutionUnit::upload_window(const Program::Impl &program,
        const GpuResourceStore &gpu,
        std::uint64_t &upload_bytes,
        std::string &error) {
        const auto &w = *state->window;
        const auto &profile = *program.PACKAGE.window_lifecycle;
        const auto &outputs = program.PACKAGE.passes[profile.project_pass()].outputs;
        struct Upload {
            std::uint64_t &upload_bytes;
            GLuint buffer;
            std::string &error;
        };
        const auto upload =
            [](void *opaque, std::span<const std::byte> bytes) -> std::expected<void, std::string> {
            auto &c = *static_cast<Upload *>(opaque);
            const auto previous = static_cast<GLuint>(integer(GL_COPY_WRITE_BUFFER_BINDING));
            glBindBuffer(GL_COPY_WRITE_BUFFER, c.buffer);
            glBufferSubData(
                GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(bytes.size()), bytes.data());
            glBindBuffer(GL_COPY_WRITE_BUFFER, previous);
            if (!gl_ok(c.error, "uploading staged window buffer")) return std::unexpected(c.error);
            c.upload_bytes += bytes.size();
            return {};
        };
        for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
            const auto ref = outputs[slot];
            Upload call{upload_bytes,
                ref.kind == ResourceKind::MeshIndices ? gpu.vaos[ref.index].index_stream
                                                      : gpu.buffer(ref),
                error};
            if (profile.worker_version) {
                const auto bytesValue = w.worker->pin.output(slot);
                if (!bytesValue.empty()) {
                    if (auto done = upload(&call, bytesValue); !done)
                        return fail(error, "window buffer upload: " + done.error());
                }
            } else {
                const auto range = w.ranges[slot];
                if (!range.bytes) continue;
                if (auto done =
                        state->instance.with_read_range(range.offset, range.bytes, upload, &call);
                    !done)
                    return fail(error, "window buffer upload: " + done.error());
            }
        }
        return true;
    }
}  // namespace hyprimate::shader

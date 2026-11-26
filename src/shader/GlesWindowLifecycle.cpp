#include "GlesRuntimePrivate.hpp"
#ifdef HYPRIMATE_ENABLE_WASM

#include <cstring>
#include <ranges>

namespace hyprimate::shader {
    using namespace gles_detail;
    namespace {
        bool box(const double (&v)[4], bool positive = false) {
            return std::ranges::all_of(v, [](double x) { return std::isfinite(x); }) &&
                (!positive || (v[2] > 0 && v[3] > 0 &&
                    std::isfinite(v[0] + v[2]) && std::isfinite(v[1] + v[3])));
        }
        bool zero_box(const double (&v)[4]) {
            return std::ranges::all_of(v, [](double x) { return x == 0; });
        }
        bool observation_ok(const HyprimateWindowObservationV1 &v, unsigned phase) {
            const auto finite = [](double x) { return std::isfinite(x); };
            return v.tick && v.event <= HYPRIMATE_RESIZE &&
                (v.previous_event == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT || v.previous_event <= HYPRIMATE_RESIZE) &&
                v.phase == phase && !v.reserved && !(v.flags & ~0x1FFFU) && !(v.motion_flags & ~0xFFU) &&
                v.edge <= HYPRIMATE_WINDOW_EDGE_RIGHT && v.opening_edge <= HYPRIMATE_WINDOW_EDGE_RIGHT &&
                finite(v.delta_s) && v.delta_s >= 0 && finite(v.event_elapsed_s) && v.event_elapsed_s >= 0 &&
                finite(v.sample_s) && finite(v.requested_duration_s) && finite(v.scale) && v.scale > 0 &&
                box(v.body, true) && box(v.capture, true) && box(v.goal_body, true) && box(v.rest_capture, true) &&
                box(v.screen, true) && box(v.work_area, true) && box(v.motion_from_body) && box(v.motion_from_capture) &&
                box(v.motion_body) && box(v.motion_capture) && box(v.presented_body) && box(v.previous_presented_body) &&
                std::ranges::all_of(v.pointer, finite) && std::ranges::all_of(v.edge_frame, finite) &&
                ((v.flags & HYPRIMATE_WINDOW_POINTER_VALID) || (v.pointer[0] == 0 && v.pointer[1] == 0)) &&
                (v.edge != HYPRIMATE_WINDOW_EDGE_NONE ||
                    std::ranges::all_of(v.edge_frame, [](double x) { return x == 0; })) &&
                ((v.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) ||
                    (!(v.motion_flags & (HYPRIMATE_WINDOW_TRANSLATED | HYPRIMATE_WINDOW_RESIZED |
                        HYPRIMATE_WINDOW_CAPTURE_CHANGED)) &&
                     zero_box(v.motion_from_body) && zero_box(v.motion_from_capture) &&
                     zero_box(v.motion_body) && zero_box(v.motion_capture))) &&
                ((v.motion_flags & HYPRIMATE_WINDOW_PRESENTED_GEOMETRY) ||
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
                    const unsigned n = v.type == ValueType::Vec2 ? 2 : v.type == ValueType::Vec3 ? 3 :
                        v.type == ValueType::Vec4 ? 4 : 1;
                    for (unsigned j = 0; j < n; ++j)
                        if (!std::isfinite(v.numbers[j]) || v.numbers[j] < p.minimum || v.numbers[j] > p.maximum)
                            return false;
                }
            }
            return true;
        }
        bool step_ok(const HyprimateWindowStepResultV1 &v, unsigned event, bool may_drive) {
            if (v.status > HYPRIMATE_WINDOW_COMPLETE || v.action > HYPRIMATE_WINDOW_RELEASE ||
                v.reserved[0] || v.reserved[1] || !box(v.body)) return false;
            if (v.action == HYPRIMATE_WINDOW_DRIVE)
                return may_drive && event == HYPRIMATE_OPEN && v.status == HYPRIMATE_WINDOW_DRAW && box(v.body, true);
            if (v.action == HYPRIMATE_WINDOW_RELEASE && event == HYPRIMATE_CLOSE) return false;
            return std::ranges::all_of(v.body, [](double x) { return x == 0; });
        }
        bool pose_ok(const HyprimateWindowPoseResultV1 &v) {
            if ((v.flags & ~HYPRIMATE_WINDOW_CLIP_PRESENT) || !box(v.bounds, true) ||
                !box(v.clip) || !std::isfinite(v.progress)) return false;
            if (!(v.flags & HYPRIMATE_WINDOW_CLIP_PRESENT))
                return std::ranges::all_of(v.clip, [](double x) { return x == 0; });
            return box(v.clip, true) && v.clip[0] >= v.bounds[0] && v.clip[1] >= v.bounds[1] &&
                v.clip[0] + v.clip[2] <= v.bounds[0] + v.bounds[2] &&
                v.clip[1] + v.clip[3] <= v.bounds[1] + v.bounds[3];
        }
        bool frame_ok(const Frame &f) {
            const auto finite = [](float x) { return std::isfinite(x); };
            return finite(f.progress) && finite(f.elapsed) && finite(f.delta) && finite(f.duration) &&
                finite(f.width) && finite(f.height) && finite(f.scale) &&
                f.width > 0 && f.height > 0 && f.scale > 0 &&
                finite(f.pointer_x) && finite(f.pointer_y) && finite(f.direction) &&
                std::ranges::all_of(f.geometry, finite) &&
                std::ranges::all_of(f.previous_geometry, finite) && std::ranges::all_of(f.velocity, finite);
        }
    }

    bool Instance::Impl::run_window_cpu(std::size_t index, const HyprimateWindowObservationV1 &observation,
        HyprimateWindowStepResultV1 *step, HyprimateWindowPoseResultV1 *pose, std::string &error,
        std::uint64_t required_parameters) {
        const auto &pass = owner->package.passes[index];
        struct Call {
            Impl &self;
            const Pass &pass;
            const HyprimateWindowObservationV1 &observation;
            HyprimateWindowStepResultV1 *step;
            HyprimateWindowPoseResultV1 *pose;
            std::string &error;
            std::uint32_t outputs = 0;
            std::uint64_t required, written = 0;
            bool result = false;
        } call{*this, pass, observation, step, pose, error, 0, required_parameters};
        const auto callback = [](void *opaque, wasm::Operation op, std::uint32_t slot,
                                  std::uint32_t offset, std::span<std::byte> data) -> std::int32_t {
            auto &c = *static_cast<Call *>(opaque);
            auto &cpu = *c.self.cpu;
            const auto reject = [&](const char *message) { c.error = message; return -1; };
            switch (op) {
                case wasm::Operation::WindowLastPromotedTick:
                    std::memcpy(data.data(), &cpu.window->committed.tick, sizeof cpu.window->committed.tick); return 0;
                case wasm::Operation::WindowEdgeSides:
                    return static_cast<std::int32_t>(cpu.window->edge_sides);
                case wasm::Operation::WindowObservation:
                    std::memcpy(data.data(), &c.observation, sizeof c.observation); return 0;
                case wasm::Operation::WindowStepResult:
                    if (!c.step || c.result) return reject("unexpected or duplicate step result");
                    std::memcpy(c.step, data.data(), sizeof *c.step); c.result = true; return 0;
                case wasm::Operation::WindowPoseResult:
                    if (!c.pose || c.result) return reject("unexpected or duplicate pose result");
                    std::memcpy(c.pose, data.data(), sizeof *c.pose); c.result = true; return 0;
                case wasm::Operation::Parameter: {
                    if (slot >= cpu.values.size()) return reject("parameter index out of range");
                    const auto wire = encode_window_parameter(cpu.values[slot]);
                    std::memcpy(data.data(), &wire, sizeof wire); return 0;
                }
                case wasm::Operation::SetParameter: {
                    if (!c.pose || slot >= c.pass.cpu_parameters.size()) return reject("undeclared parameter write");
                    HyprimateParameterV1 wire{}; std::memcpy(&wire, data.data(), sizeof wire);
                    const auto i = c.pass.cpu_parameters[slot];
                    if (!decode_window_parameter(wire, c.self.owner->package.parameters[i], cpu.values[i]))
                        return reject("invalid typed parameter value");
                    if (c.required) c.written |= std::uint64_t{1} << i;
                    return 0;
                }
                case wasm::Operation::OutputInfo: {
                    if (slot >= c.pass.outputs.size()) return reject("undeclared output slot");
                    const auto ref = c.pass.outputs[slot];
                    const HyprimateOutputV1 wire{HYPRIMATE_BUFFER,
                        static_cast<std::uint32_t>(c.self.owner->package.buffers[ref.index].bytes), 0, 0, 0, 0};
                    std::memcpy(data.data(), &wire, sizeof wire); return 0;
                }
                case wasm::Operation::WindowStageOutput: {
                    if (!c.pose || slot >= c.pass.outputs.size()) return reject("undeclared staged output");
                    const auto mask = std::uint32_t{1} << slot;
                    if (c.outputs & mask) return reject("duplicate staged output");
                    const auto ref = c.pass.outputs[slot];
                    if (data.size() > c.self.owner->package.buffers[ref.index].bytes)
                        return reject("staged output exceeds capacity");
                    cpu.window->ranges[slot] = {offset, static_cast<std::uint32_t>(data.size())};
                    c.outputs |= mask; return 0;
                }
                default: return reject("operation unavailable to window lifecycle");
            }
        };
        if (auto executed = cpu->instance.run_window(owner->passes[index].cpu_function, callback, &call,
                wasm_profile ? &wasm_stats : nullptr); !executed)
            return fail(error, pass.name + ": " + (error.empty() ? executed.error() : error));
        if ((step || pose) && !call.result) return fail(error, pass.name + ": missing result");
        if (pose && call.outputs != (std::uint32_t{1} << pass.outputs.size()) - 1)
            return fail(error, pass.name + ": missing staged output");
        if ((call.written & call.required) != call.required)
            return fail(error, pass.name + ": missing required GPU update parameter write");
        return true;
    }

    bool Instance::observe_window(const HyprimateWindowObservationV1 &input, const Values &values,
        HyprimateWindowStepResultV1 &result, std::string &error, std::uint32_t edge_sides) {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->faulted || !m_impl->cpu || !m_impl->cpu->window)
            return fail(error, "no usable window lifecycle instance");
        auto &self = *m_impl;
        auto &w = *self.cpu->window;
        if (!observation_ok(input, HYPRIMATE_WINDOW_OBSERVE) ||
            std::ranges::find(self.owner->package.events, static_cast<Event>(input.event)) == self.owner->package.events.end() ||
            input.tick <= w.accepted_tick) return fail(error, "invalid or duplicate window observation");
        constexpr std::uint32_t directions =
            (1U << HYPRIMATE_WINDOW_EDGE_TOP) | (1U << HYPRIMATE_WINDOW_EDGE_BOTTOM) |
            (1U << HYPRIMATE_WINDOW_EDGE_LEFT) | (1U << HYPRIMATE_WINDOW_EDGE_RIGHT);
        constexpr std::uint32_t allowed = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE | directions |
            HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;
        const auto &package = self.owner->package;
        const bool open_close = input.event == HYPRIMATE_WINDOW_OPEN || input.event == HYPRIMATE_WINDOW_CLOSE;
        const bool authorized = package.window_lifecycle->edge_sides && open_close &&
            !(input.flags & HYPRIMATE_WINDOW_WORKSPACE_BYPASS);
        const auto directional = edge_sides & directions;
        if ((edge_sides & ~allowed) || (!authorized && edge_sides) ||
            ((edge_sides & HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE) == 0 && edge_sides) ||
            ((edge_sides & HYPRIMATE_WINDOW_EDGE_SIDES_ALONE) && directional))
            return fail(error, "invalid window edge-sides mask");
        w.edge_sides = edge_sides;
        if ((!w.have_bank || w.bank != values) && !bank_ok(self.owner->package, values))
            return fail(error, "invalid window parameter bank");
        const bool event_changed = w.accepted_tick && input.event != w.observation.event;
        if (!w.have_bank || w.bank != values || event_changed) {
            w.bank = values; self.cpu->values = values; w.have_bank = true;
        }
        w.has_stage = false; w.projected = false;
        if (event_changed && input.event == HYPRIMATE_CLOSE) w.has_commit = false;
        if (auto started = self.cpu->instance.begin_tick(); !started) {
            self.faulted = true; return fail(error, "WASM window tick: " + started.error());
        }
        auto wire = input;
        if (!w.initialized) {
            wire.phase = HYPRIMATE_WINDOW_INITIALIZE;
            if (!self.run_window_cpu(0, wire, nullptr, nullptr, error)) { self.faulted = true; return false; }
            w.initialized = true; ++self.stats.initialize_passes;
        }
        wire.phase = HYPRIMATE_WINDOW_OBSERVE;
        HyprimateWindowStepResultV1 step{};
        if (!self.run_window_cpu(1, wire, &step, nullptr, error) ||
            !step_ok(step, input.event, self.owner->package.window_lifecycle->drive_body)) {
            self.faulted = true; if (error.empty()) error = "invalid window step result"; return false;
        }
        ++self.stats.update_passes;
        w.accepted_tick = input.tick; w.observation = input; w.step = step;
        if (step.status != HYPRIMATE_WINDOW_DRAW || (input.flags & HYPRIMATE_WINDOW_WORKSPACE_BYPASS))
            w.has_commit = false;
        result = step; return true;
    }

    bool Instance::project_window(const HyprimateWindowObservationV1 &input, const Frame &frame, std::string &error) {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->faulted || !m_impl->cpu || !m_impl->cpu->window)
            return fail(error, "no usable window lifecycle instance");
        auto &self = *m_impl;
        auto &w = *self.cpu->window;
        if (!observation_ok(input, HYPRIMATE_WINDOW_PROJECT) || input.delta_s != 0 ||
            input.tick != w.accepted_tick || input.event != w.observation.event ||
            input.acquisition_seed != w.observation.acquisition_seed || input.event_seed != w.observation.event_seed ||
            input.previous_event != w.observation.previous_event ||
            input.event_elapsed_s != w.observation.event_elapsed_s ||
            input.requested_duration_s != w.observation.requested_duration_s || input.scale != w.observation.scale ||
            w.projected || w.step.status != HYPRIMATE_WINDOW_DRAW ||
            ((input.flags | w.observation.flags) & HYPRIMATE_WINDOW_WORKSPACE_BYPASS) ||
            frame.tick != input.tick || static_cast<std::uint32_t>(frame.event) != input.event ||
            !frame_ok(frame))
            return fail(error, "invalid or duplicate window projection");
        w.has_stage = false; w.projected = true;
        HyprimateWindowPoseResultV1 pose{};
        const auto &gpu = self.owner->package.window_lifecycle->gpu_update;
        std::uint64_t required_parameter_writes = 0;
        if (gpu) {
            if (self.first_owner.textures && gpu->extent_parameters) {
                for (const auto index : *gpu->extent_parameters)
                    required_parameter_writes |= std::uint64_t{1} << index;
            }
            if (gpu->run_parameter)
                required_parameter_writes |= std::uint64_t{1} << *gpu->run_parameter;
        }
        if (!self.run_window_cpu(2, input, nullptr, &pose, error, required_parameter_writes) || !pose_ok(pose)) {
            self.faulted = true; if (error.empty()) error = "invalid window pose result"; return false;
        }
        const auto &package = self.owner->package;
        const auto &outputs = package.passes[2].outputs;
        std::array<std::uint64_t, MAX_BUFFERS> required{};
        for (std::size_t i = 3; i < package.passes.size(); ++i) {
            const auto &pass = package.passes[i];
            if (pass.phase != Phase::Render) continue;
            const auto &compiled = self.owner->passes[i];
            if (const auto *mesh = pass_mesh(package, pass)) {
                const auto capacity = mesh->indices.empty() ? mesh->count : static_cast<unsigned>(mesh->indices.size());
                const auto count = mesh->drawCountParameter < 0 ? capacity :
                    static_cast<unsigned>(self.cpu->values[mesh->drawCountParameter].integer);
                const auto instances = mesh->drawInstancesParameter < 0 ? mesh->instances :
                    static_cast<unsigned>(self.cpu->values[mesh->drawInstancesParameter].integer);
                if (count > capacity || instances > mesh->instances ||
                    (mesh->drawCountParameter >= 0 && count &&
                        (mesh->indices.empty() ? mesh->primitive != Primitive::Triangles || count % 3 != 0 :
                            count != capacity))) {
                    self.faulted = true; return fail(error, "invalid window mesh draw count");
                }
                if (!count || !instances) continue; // No vertex or uniform-block reads.
                for (const auto &attr : mesh->attributes) {
                    if (!(compiled.active_attributes & (std::uint32_t{1} << attr.location))) continue;
                    const auto last = attr.divisor ? (instances - 1) / attr.divisor :
                        mesh->indices.empty() ? count - 1 : self.owner->max_indices[pass.mesh];
                    const auto end = std::uint64_t{attr.offset} + std::uint64_t{last} * attr.stride +
                        std::uint64_t{attr.components} * sizeof(float);
                    auto &bytes = required[attr.buffer.index];
                    bytes = std::max(bytes, end);
                }
            }
            // Reflected std140 block sizes include padding, all of which must be
            // staged as finite float lanes before this render can read the buffer.
            for (unsigned j = 0; j < compiled.block_count; ++j) {
                const auto &block = compiled.blocks[j];
                auto &bytes = required[block.buffer.index];
                bytes = std::max(bytes, static_cast<std::uint64_t>(block.bytes));
            }
        }
        const auto finite = [](void *, std::span<const std::byte> bytes) -> std::expected<void, std::string> {
            for (std::size_t at = 0; at < bytes.size(); at += sizeof(float)) {
                float value; std::memcpy(&value, bytes.data() + at, sizeof value);
                if (!std::isfinite(value)) return std::unexpected("nonfinite staged float data");
            }
            return {};
        };
        for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
            const auto range = w.ranges[slot];
            if (required[outputs[slot].index] != range.bytes || (!range.bytes && range.offset)) {
                self.faulted = true; return fail(error, "staged output does not match active mesh and block coverage");
            }
            if (auto checked = self.cpu->instance.with_read_range(range.offset, range.bytes, finite, nullptr); !checked) {
                self.faulted = true; return fail(error, "invalid staged output: " + checked.error());
            }
        }
        w.staged = {input.tick, pose, frame};
        w.staged.frame.progress = pose.progress;
        w.staged_values = self.cpu->values; w.has_stage = true;
        ++self.stats.update_passes; return true;
    }

    bool Instance::Impl::upload_window(std::string &error) {
        auto &w = *cpu->window;
        const auto &outputs = owner->package.passes[2].outputs;
        struct Upload { Impl &self; Ref ref; std::string &error; };
        const auto upload = [](void *opaque, std::span<const std::byte> bytes) -> std::expected<void, std::string> {
            auto &c = *static_cast<Upload *>(opaque);
            const auto previous = static_cast<GLuint>(integer(GL_COPY_WRITE_BUFFER_BINDING));
            glBindBuffer(GL_COPY_WRITE_BUFFER, c.self.buffer(c.ref));
            glBufferSubData(GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(bytes.size()), bytes.data());
            glBindBuffer(GL_COPY_WRITE_BUFFER, previous);
            if (!gl_ok(c.error, "uploading staged window buffer")) return std::unexpected(c.error);
            c.self.stats.upload_bytes += bytes.size(); return {};
        };
        for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
            const auto range = w.ranges[slot];
            if (!range.bytes) continue;
            Upload call{*this, outputs[slot], error};
            if (auto done = cpu->instance.with_read_range(range.offset, range.bytes, upload, &call); !done)
                return fail(error, "window buffer upload: " + done.error());
        }
        return true;
    }
}  // namespace hyprimate::shader
#endif

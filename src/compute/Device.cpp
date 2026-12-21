#include <algorithm>
#include <limits>
#include <type_traits>

#include "DevicePrivate.hpp"
#include "KernelSource.hpp"
#include "gl/Gles2Capabilities.hpp"
#include "gl/ShaderCompile.hpp"
#include "gl/Storage.hpp"

namespace hyprimate::compute {
    using namespace detail;
    namespace {
        std::string gl_string(GLenum key) {
            const auto *value = glGetString(key);
            return value ? reinterpret_cast<const char *>(value) : "";
        }
        bool has(std::span<const std::string_view> exts, std::string_view name) {
            return std::ranges::find(exts, name) != exts.end();
        }
        unsigned format_index(Type type) {
            return (type.scalar == Element::Int ? 0 : 2) + (type.lanes > 1);
        }
        std::string candidate_limit(const StageLimits &limit, const KernelDesc &desc) {
            if (!limit.available) return limit.reason;
            if (desc.inputs.size() > limit.inputs) return "input count exceeds stage sampler limit";
            if (desc.outputs.size() > limit.outputs) return "output count exceeds writable slots";
            const auto components = 4 + desc.inputs.size() * 4;
            if (components > limit.parameter_components)
                return "input metadata exceeds stage uniform limit";
            auto remaining = limit.parameter_components - components;
            for (const auto &slot : desc.parameters) {
                if (slot.type.lanes > remaining)
                    return "parameter components exceed stage uniform limit";
                remaining -= slot.type.lanes;
            }
            return {};
        }
        void set_domain(GLint location, Domain domain, Statistics &statistics) {
            if (location < 0) return;
            glUniform3i(location,
                static_cast<GLint>(domain.x),
                static_cast<GLint>(domain.y),
                static_cast<GLint>(domain.z));
            ++statistics.uniform_updates;
        }
        void set_parameter(GLint location, const ParameterValue &value, Statistics &statistics) {
            if (location < 0) return;
            std::visit(
                [&](const auto &numbers) {
                    using Value = typename std::remove_cvref_t<decltype(numbers)>::value_type;
                    if constexpr (std::is_same_v<Value, float>) {
                        constexpr std::array uniforms{
                            glUniform1fv, glUniform2fv, glUniform3fv, glUniform4fv};
                        uniforms[value.lanes - 1](location, 1, numbers.data());
                    } else if constexpr (std::is_same_v<Value, std::int32_t>) {
                        constexpr std::array uniforms{
                            glUniform1iv, glUniform2iv, glUniform3iv, glUniform4iv};
                        uniforms[value.lanes - 1](location, 1, numbers.data());
                    } else {
                        constexpr std::array uniforms{
                            glUniform1uiv, glUniform2uiv, glUniform3uiv, glUniform4uiv};
                        uniforms[value.lanes - 1](location, 1, numbers.data());
                    }
                },
                value.data);
            ++statistics.uniform_updates;
        }
    }  // namespace

    Result<void> State::enter(bool inside_batch) const {
        if (!current())
            return std::unexpected("compute device requires its live owner context and thread");
        if (stranded_batch.load(std::memory_order_relaxed))
            return std::unexpected("compute batch was destroyed outside its owner context");
        if (inside_batch != scope.active)
            return std::unexpected(inside_batch
                                       ? "compute batch is no longer active"
                                       : "operation is not allowed inside a compute batch");
        return {};
    }
    Result<void> State::can_change_program() const {
        if (gles2) {
            const auto program = integer(GL_CURRENT_PROGRAM);
            if (program) {
                GLint pending{}, linked{};
                glGetProgramiv(static_cast<GLuint>(program), GL_DELETE_STATUS, &pending);
                glGetProgramiv(static_cast<GLuint>(program), GL_LINK_STATUS, &linked);
                if (pending || !linked)
                    return std::unexpected(
                        "compute cannot replace a delete-pending or unlinked caller program");
            }
            return {};
        }
        if (integer(GL_TRANSFORM_FEEDBACK_ACTIVE) && !integer(GL_TRANSFORM_FEEDBACK_PAUSED))
            return std::unexpected("compute cannot run during active unpaused transform feedback");
        constexpr GLenum pipeline_binding = 0x825A, primitives_generated = 0x8C87;
        if ((caps.major > 3 || caps.minor >= 1) && integer(pipeline_binding))
            return std::unexpected("compute cannot borrow a context with a bound program pipeline");
        const auto program = integer(GL_CURRENT_PROGRAM);
        if (program) {
            GLint pending{};
            glGetProgramiv(static_cast<GLuint>(program), GL_DELETE_STATUS, &pending);
            if (pending)
                return std::unexpected("compute cannot replace a delete-pending caller program");
            GLint linked{};
            glGetProgramiv(static_cast<GLuint>(program), GL_LINK_STATUS, &linked);
            if (!linked)
                return std::unexpected(
                    "compute cannot restore a caller program after failed relink");
        }
        GLint query{};
        glGetQueryiv(GL_ANY_SAMPLES_PASSED, GL_CURRENT_QUERY, &query);
        if (query) return std::unexpected("compute cannot run inside an active visibility query");
        glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, GL_CURRENT_QUERY, &query);
        if (query)
            return std::unexpected(
                "compute cannot run inside an active conservative visibility query");
        glGetQueryiv(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, GL_CURRENT_QUERY, &query);
        if (query) return std::unexpected("compute cannot contaminate a transform feedback query");
        if (primitives_query) {
            glGetQueryiv(primitives_generated, GL_CURRENT_QUERY, &query);
            if (query) return std::unexpected("compute cannot contaminate a primitive count query");
        }
        return {};
    }
    bool State::rectangles_active() const {
        constexpr GLenum mode = 0x8F13, count = 0x8F15;  // EXT_window_rectangles
        constexpr GLint exclusive = 0x8F11;
        return window_rectangles && (integer(mode) != exclusive || integer(count) != 0);
    }
    void State::end_batch() noexcept {
        if (!scope.active) return;
        if (scope.raster_outputs && !gles2) end_raster(*raster);
        if (scope.native_outputs)
            native.restore(std::span(scope.images).first(scope.native_outputs));
        for (unsigned i = 0; i < scope.samplers; ++i) {
            if (!scope.units[i].used) continue;
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(scope.units[i].texture));
            if (!gles2) glBindSampler(i, static_cast<GLuint>(scope.units[i].sampler));
        }
        if (scope.uses_samplers) glActiveTexture(scope.active_texture);
        glUseProgram(scope.program);
        scope.active = false;
    }
    void State::release_gl() noexcept {
        end_batch();
        for (auto &kernel : kernels) {
            // A live context permits normal destruction. Abandon is used by
            // Device::abandon instead, when no GL call is legal.
            if (kernel->gles2_executor) kernel->gles2_executor->release();
            glDeleteProgram(kernel->name);
            if (kernel->loop) glDeleteProgram(kernel->loop->name);
        }
        if (raster) release_raster(*raster);
        if (draw_fb) glDeleteFramebuffers(1, &draw_fb);
        if (read_fb) glDeleteFramebuffers(1, &read_fb);
        for (const auto &name : names) glDeleteTextures(1, &name);
    }
    void State::account_held(const Storage &storage) noexcept {
        held_bytes.fetch_add(storage.bytes, std::memory_order_relaxed);
    }
    void State::release_held(const Storage &storage) noexcept {
        held_bytes.fetch_sub(storage.bytes, std::memory_order_relaxed);
    }
    GLbitfield State::image_hazard(const Storage &storage) const {
        return storage.access > image ? IMAGE_BARRIER : 0;
    }
    GLbitfield State::write_hazard(const Storage &storage, GLbitfield consumer) const {
        const auto visible = consumer == FETCH_BARRIER         ? fetch
                             : consumer == FRAMEBUFFER_BARRIER ? framebuffer
                                                               : update;
        return storage.image_write > visible ? consumer : 0;
    }
    void State::synchronize(GLbitfield bits) {
        // ES2 orders framebuffer writes and subsequent texture reads in the
        // same command stream; the ES3 memory-barrier entry point is absent.
        if (gles2 || !bits) return;
        native.barrier(bits);
        ++stats.barriers;
        if (bits & FETCH_BARRIER) {
            fetch = serial;
            ++stats.fetch_barriers;
        }
        if (bits & FRAMEBUFFER_BARRIER) {
            framebuffer = serial;
            ++stats.framebuffer_barriers;
        }
        if (bits & UPDATE_BARRIER) {
            update = serial;
            ++stats.update_barriers;
        }
        if (bits & IMAGE_BARRIER) {
            image = serial;
            ++stats.image_barriers;
        }
    }

    Backend Kernel::backend() const noexcept {
        return program_ ? program_->backend : Backend::Auto;
    }
    std::string_view Kernel::fallback_reason() const noexcept {
        return program_ ? std::string_view(program_->fallback) : std::string_view{};
    }
    bool Kernel::single_dispatch_loop() const noexcept {
        return program_ && program_->loop;
    }
    std::string_view Kernel::loop_reason() const noexcept {
        return program_ ? std::string_view(program_->loop_reason) : std::string_view{};
    }

    Batch::Batch() noexcept = default;
    Batch::~Batch() {
        reset();
    }
    Batch::Batch(Batch &&) noexcept = default;
    Batch &Batch::operator=(Batch &&other) noexcept {
        if (this != &other) {
            reset();
            state_ = std::move(other.state_);
        }
        return *this;
    }
    void Batch::reset() noexcept {
        if (const auto state = state_.lock()) {
            if (state->current())
                state->end_batch();
            else
                state->stranded_batch.store(true, std::memory_order_relaxed);
        }
        state_.reset();
    }
    Result<void> Batch::dispatch(const Kernel &kernel,
        FieldsIn inputs,
        FieldsOut outputs,
        std::span<const ParameterValue> parameters) {
        const auto state = state_.lock();
        if (!state) return std::unexpected("expired compute batch");
        if (auto entered = state->enter(true); !entered) return entered;
        auto &scope = state->scope;
        if (scope.faulted) return std::unexpected("compute batch has faulted");
        if (!kernel.program_ || kernel.state_.lock() != state)
            return std::unexpected("kernel belongs to another device generation");
        const auto &program = *kernel.program_;
        const auto fail = [&](std::string_view reason) -> Result<void> {
            return std::unexpected("kernel '" + program.desc.name + "': " + std::string(reason));
        };
        const bool native = program.backend == Backend::Native;
        if (inputs.size() != program.desc.inputs.size() ||
            outputs.size() != program.desc.outputs.size() ||
            parameters.size() != program.desc.parameters.size())
            return fail("wrong dispatch arity");
        if (inputs.size() > scope.samplers ||
            outputs.size() > (native ? scope.native_outputs : scope.raster_outputs))
            return fail("bindings exceed the declared batch limits");
        const auto valid_field = [&](const Field *field, Type type) {
            return field && field->storage_ && !field->storage_->faulted &&
                   field->desc_.type == type && field->state_.lock() == state;
        };
        GLbitfield barriers{};
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (!valid_field(inputs[i], program.desc.inputs[i].type))
                return fail("invalid input field type, ownership or liveness");
            if (program.gles2 || program.inputs[i].sampler >= 0)
                barriers |= state->write_hazard(*inputs[i]->storage_, FETCH_BARRIER);
            if (program.gles2) {
                scope.gles2_inputs[i] = {inputs[i]->storage_->name,
                    inputs[i]->storage_->width,
                    inputs[i]->storage_->height,
                    inputs[i]->desc_.domain};
            } else if (program.inputs[i].sampler >= 0 && !scope.units[i].used) {
                return fail("sampler was not declared by the batch");
            }
        }
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            const auto *field = outputs[i];
            if (!valid_field(field, program.desc.outputs[i].type))
                return fail("invalid output field type, ownership or liveness");
            if (i && field->desc_.domain != outputs[0]->desc_.domain)
                return fail("outputs must have an equal logical domain");
            if (std::ranges::find(inputs, field) != inputs.end() ||
                std::find(outputs.begin(), outputs.begin() + i, field) != outputs.begin() + i)
                return fail("read/write alias or duplicate output");
            barriers |= native ? state->image_hazard(*field->storage_)
                               : state->write_hazard(*field->storage_, FRAMEBUFFER_BARRIER);
            scope.outputs[i] = {field->storage_->name, field->storage_->format};
            if (program.gles2) scope.gles2_outputs[i] = field->storage_->name;
        }
        for (std::size_t i = 0; i < parameters.size(); ++i)
            if (parameters[i].type() != program.desc.parameters[i].type)
                return fail("wrong parameter type");

        state->synchronize(barriers);
        if (program.gles2) {
            const auto submitted = program.gles2_executor->dispatch_gpu(
                std::span(scope.gles2_inputs).first(inputs.size()),
                std::span(scope.gles2_outputs).first(outputs.size()),
                parameters,
                outputs[0]->desc_.domain,
                outputs[0]->layout_.width,
                outputs[0]->layout_.height);
            if (!submitted) {
                scope.faulted = true;
                for (auto *field : outputs) field->storage_->faulted = true;
                return fail(submitted.error());
            }
        } else {
            glUseProgram(program.name);
            set_domain(program.domain, outputs[0]->desc_.domain, state->stats);
            if (program.width >= 0) {
                glUniform1i(program.width, static_cast<GLint>(outputs[0]->layout_.width));
                ++state->stats.uniform_updates;
            }
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const auto [sampler, size] = program.inputs[i];
                if (sampler >= 0) {
                    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
                    glBindTexture(GL_TEXTURE_2D, inputs[i]->storage_->name);
                    glBindSampler(static_cast<GLuint>(i), 0);
                    glUniform1i(sampler, static_cast<GLint>(i));
                    ++state->stats.uniform_updates;
                }
                set_domain(size, inputs[i]->desc_.domain, state->stats);
            }
            for (std::size_t i = 0; i < parameters.size(); ++i)
                set_parameter(program.parameters[i], parameters[i], state->stats);
            const auto bindings = std::span(scope.outputs).first(outputs.size());
            const auto layout = outputs[0]->layout_;
            Result<void> submitted = native ? state->native.submit(layout, bindings, state->caps)
                                            : submit_raster(*state->raster, layout, bindings);
            if (!submitted) {
                scope.faulted = true;
                for (auto *field : outputs) field->storage_->faulted = true;
                return fail(submitted.error());
            }
            if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
                scope.faulted = true;
                for (auto *field : outputs) field->storage_->faulted = true;
                return fail("GLES error " + std::to_string(error) + " during dispatch");
            }
        }
        const auto serial = ++state->serial;
        for (std::size_t i = 0; i < inputs.size(); ++i)
            if (program.gles2 || program.inputs[i].sampler >= 0)
                inputs[i]->storage_->access = serial;
        for (auto *field : outputs) {
            field->storage_->access = serial;
            field->storage_->image_write = native ? serial : 0;
        }
        ++(native ? state->stats.native_dispatches : state->stats.slibs_dispatches);
        return {};
    }

    Result<void> Batch::iterate(const Kernel &kernel,
        std::span<Field *const> inputs,
        FieldsOut outputs,
        std::span<const ParameterValue> parameters,
        unsigned count) {
        const auto state = state_.lock();
        if (!state) return std::unexpected("expired compute batch");
        if (!kernel.program_ || kernel.state_.lock() != state)
            return std::unexpected("kernel belongs to another device generation");
        const auto &program = *kernel.program_;
        const auto fail = [&](std::string_view reason) -> Result<void> {
            return std::unexpected("kernel '" + program.desc.name + "': " + std::string(reason));
        };
        if (!program.desc.loop) return fail("iterate requires a loop descriptor");
        const auto &loop = *program.desc.loop;
        constexpr std::size_t MAX_BINDINGS = 32;
        if (inputs.size() != program.desc.inputs.size() ||
            outputs.size() != program.desc.outputs.size() ||
            parameters.size() != program.desc.parameters.size() || inputs.size() > MAX_BINDINGS ||
            outputs.size() > MAX_BINDINGS)
            return fail("wrong dispatch arity");
        if (parameters[loop.counter].type() != Type{Element::Int, 1})
            return fail("wrong parameter type");

        if (!program.loop || count != loop.count) {
            std::array<Field *, MAX_BINDINGS> sides{}, out{};
            std::array<const Field *, MAX_BINDINGS> in{};
            std::ranges::copy(inputs, sides.begin());
            std::ranges::copy(outputs, out.begin());
            std::vector<ParameterValue> values(parameters.begin(), parameters.end());
            auto &counter = std::get<std::array<std::int32_t, 4>>(values[loop.counter].data)[0];
            for (unsigned k = 0; k < count; ++k, ++counter) {
                std::ranges::copy(std::span(sides).first(inputs.size()), in.begin());
                if (auto done = dispatch(
                        kernel, {in.data(), inputs.size()}, {out.data(), outputs.size()}, values);
                    !done)
                    return done;
                for (const auto &pair : loop.feedback)
                    std::swap(sides[pair.input], out[pair.output]);
            }
            return {};
        }

        if (auto entered = state->enter(true); !entered) return entered;
        auto &scope = state->scope;
        if (scope.faulted) return std::unexpected("compute batch has faulted");
        if (inputs.size() > scope.samplers)
            return fail("bindings exceed the declared batch limits");
        const auto &linked = *program.loop;
        const auto valid_field = [&](const Field *field, Type type) {
            return field && field->storage_ && !field->storage_->faulted &&
                   field->desc_.type == type && field->state_.lock() == state;
        };
        const auto pair_of_input = [&](std::size_t i) {
            return std::ranges::find(loop.feedback, i, &KernelLoop::Feedback::input);
        };
        GLbitfield barriers{};
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (!valid_field(inputs[i], program.desc.inputs[i].type))
                return fail("invalid input field type, ownership or liveness");
            if (pair_of_input(i) != loop.feedback.end()) {
                // A side that changes during the loop may not also be sampled.
                if (std::ranges::count(inputs, inputs[i]) != 1)
                    return fail("feedback input is also bound as another input");
                barriers |= state->image_hazard(*inputs[i]->storage_);
            } else if (linked.inputs[i].sampler >= 0) {
                if (!scope.units[i].used) return fail("sampler was not declared by the batch");
                barriers |= state->write_hazard(*inputs[i]->storage_, FETCH_BARRIER);
            }
        }
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            const auto *field = outputs[i];
            if (!valid_field(field, program.desc.outputs[i].type))
                return fail("invalid output field type, ownership or liveness");
            if (i && field->desc_.domain != outputs[0]->desc_.domain)
                return fail("outputs must have an equal logical domain");
            if (std::ranges::find(inputs, field) != inputs.end() ||
                std::find(outputs.begin(), outputs.begin() + i, field) != outputs.begin() + i)
                return fail("read/write alias or duplicate output");
            barriers |= state->image_hazard(*field->storage_);
        }
        std::array<NativeBackend::LoopSides, MAX_BINDINGS> sides{};
        for (std::size_t k = 0; k < loop.feedback.size(); ++k) {
            const auto &input = *inputs[loop.feedback[k].input];
            const auto &output = *outputs[loop.feedback[k].output];
            if (input.desc_ != output.desc_ || input.layout_ != output.layout_)
                return fail("feedback sides must have equal descriptors and layouts");
            sides[k] = {{input.storage_->name, input.storage_->format},
                {output.storage_->name, output.storage_->format}};
        }
        for (std::size_t i = 0; i < parameters.size(); ++i)
            if (parameters[i].type() != program.desc.parameters[i].type)
                return fail("wrong parameter type");

        state->synchronize(barriers);
        glUseProgram(linked.name);
        set_domain(linked.domain, outputs[0]->desc_.domain, state->stats);
        if (linked.width >= 0) {
            glUniform1i(linked.width, static_cast<GLint>(outputs[0]->layout_.width));
            ++state->stats.uniform_updates;
        }
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const auto [sampler, size] = linked.inputs[i];
            if (sampler >= 0) {
                glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
                glBindTexture(GL_TEXTURE_2D, inputs[i]->storage_->name);
                glBindSampler(static_cast<GLuint>(i), 0);
                glUniform1i(sampler, static_cast<GLint>(i));
                ++state->stats.uniform_updates;
            }
            set_domain(size, inputs[i]->desc_.domain, state->stats);
        }
        for (std::size_t i = 0; i < parameters.size(); ++i)
            set_parameter(linked.parameters[i], parameters[i], state->stats);
        const auto fault = [&] {
            scope.faulted = true;
            for (auto *field : outputs) field->storage_->faulted = true;
            for (const auto &pair : loop.feedback) inputs[pair.input]->storage_->faulted = true;
        };
        if (auto submitted = state->native.submit_loop(
                std::span(sides).first(loop.feedback.size()), state->caps);
            !submitted) {
            fault();
            return fail(submitted.error());
        }
        if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
            fault();
            return fail("GLES error " + std::to_string(error) + " during dispatch");
        }
        const auto serial = ++state->serial;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const bool written = pair_of_input(i) != loop.feedback.end();
            if (written || linked.inputs[i].sampler >= 0) inputs[i]->storage_->access = serial;
            if (written) inputs[i]->storage_->image_write = serial;
        }
        for (auto *field : outputs) field->storage_->access = field->storage_->image_write = serial;
        ++state->stats.native_dispatches;
        return {};
    }

    Device::~Device() {
        if (state_ && state_->current())
            (void)release();
        else
            abandon();
    }
    Device::Device(Device &&) noexcept = default;
    Device &Device::operator=(Device &&other) noexcept {
        if (this != &other) {
            if (state_ && state_->current())
                (void)release();
            else
                abandon();
            state_ = std::move(other.state_);
        }
        return *this;
    }
    Result<void> Device::initialize(GlResolver resolver, Backend preference) {
        if (state_)
            return std::unexpected(
                "release or abandon the current device before initializing a new generation");
        if (!resolver.is_current || !resolver.is_current(resolver.owner))
            return std::unexpected("compute requires an owner-current context predicate");
        if (preference != Backend::Auto && preference != Backend::Native &&
            preference != Backend::Slibs)
            return std::unexpected("invalid compute backend preference");
        auto state = std::make_shared<State>();
        state->resolver = resolver;
        state->thread = std::this_thread::get_id();
        state->preference = preference;
        auto &caps = state->caps;
        const auto gles2 = gl::current_gles2_capabilities(nullptr);
        state->gles2 = gles2.is_es2_context();
        caps.version = gl_string(GL_VERSION);
        if (!state->gles2 && (!caps.version.starts_with("OpenGL ES ") || caps.version.size() < 11 ||
                                 caps.version[10] < '3'))
            return std::unexpected(
                "portable compute requires OpenGL ES 2.0+; current API: " + caps.version);
        caps.major = state->gles2 ? static_cast<unsigned>(gles2.major_version)
                                  : static_cast<unsigned>(std::max(integer(GL_MAJOR_VERSION), 0));
        caps.minor = state->gles2 ? static_cast<unsigned>(gles2.minor_version)
                                  : static_cast<unsigned>(std::max(integer(GL_MINOR_VERSION), 0));
        caps.vendor = gl_string(GL_VENDOR);
        caps.renderer = gl_string(GL_RENDERER);
        caps.texture_size = static_cast<unsigned>(std::max(integer(GL_MAX_TEXTURE_SIZE), 0));
        std::array<GLint, 2> viewport{};
        glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport.data());
        caps.viewport_width = static_cast<unsigned>(std::max(viewport[0], 0));
        caps.viewport_height = static_cast<unsigned>(std::max(viewport[1], 0));
        caps.width = std::min({caps.texture_size, caps.viewport_width, MAX_EXTENT});
        caps.height = std::min({caps.texture_size, caps.viewport_height, MAX_EXTENT});
        caps.combined_samplers =
            static_cast<unsigned>(std::max(integer(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS), 0));
        std::vector<std::string_view> extensions;
        std::string extension_storage;
        if (state->gles2) {
            extension_storage = gl_string(GL_EXTENSIONS);
            std::size_t begin = 0;
            while (begin < extension_storage.size()) {
                const auto end = extension_storage.find(' ', begin);
                const auto length =
                    (end == std::string::npos ? extension_storage.size() : end) - begin;
                if (length)
                    extensions.emplace_back(
                        std::string_view{extension_storage}.substr(begin, length));
                if (end == std::string::npos) break;
                begin = end + 1;
            }
        } else {
            const auto extension_count = std::max(integer(GL_NUM_EXTENSIONS), 0);
            extensions.reserve(static_cast<std::size_t>(extension_count));
            for (GLint i = 0; i < extension_count; ++i) {
                const auto *ext = glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i));
                if (ext) extensions.emplace_back(reinterpret_cast<const char *>(ext));
            }
        }
        state->primitives_query = !state->gles2 && (caps.major > 3 || caps.minor >= 2 ||
                                                       has(extensions, "GL_EXT_geometry_shader") ||
                                                       has(extensions, "GL_OES_geometry_shader"));
        state->window_rectangles = !state->gles2 && has(extensions, "GL_EXT_window_rectangles");
        state->reverse_pack_rows =
            !state->gles2 && has(extensions, "GL_ANGLE_pack_reverse_row_order");
        if (auto safe = state->can_change_program(); !safe) return safe;
        if (auto storage = state->initialize_storage(extensions); !storage) {
            state->release_gl();
            return storage;
        }
        if (state->gles2) {
            caps.native.reason = "native requires OpenGL ES 3.1 or newer";
            if (!gles2.fragment_highp_float || !gles2.fragment_uint32_prelude_supported) {
                caps.slibs.reason =
                    "GLES 2.0 exact packed-uint compute requires the queried highp uint32 "
                    "profile";
            } else {
                caps.slibs.inputs = std::min(
                    static_cast<unsigned>(std::max(integer(GL_MAX_TEXTURE_IMAGE_UNITS), 0)),
                    caps.combined_samplers);
                // Each output is its own pass, so the count is not hardware
                // bound; keep the per-dispatch binding scope small and finite.
                caps.slibs.outputs = 8;
                caps.slibs.combined_output_resources = caps.slibs.outputs;
                caps.slibs.parameter_components =
                    4U *
                    static_cast<unsigned>(std::max(integer(GL_MAX_FRAGMENT_UNIFORM_VECTORS), 0));
                caps.slibs.available =
                    caps.slibs.inputs != 0 && caps.slibs.parameter_components != 0;
                if (!caps.slibs.available)
                    caps.slibs.reason = "GLES 2.0 has no usable compute sampler or uniform limits";
            }
        } else {
            auto raster = configure_raster(resolver, caps, extensions);
            if (raster) {
                state->raster = std::move(*raster);
                caps.slibs.available = true;
            } else
                caps.slibs.reason = std::move(raster.error());
        }
        if (state->gles2) {
            // The strict ES2 profile and RGBA8 storage probe are the native
            // substitute; no ES3 backend is probed on this context.
        } else if (caps.major == 3 && caps.minor == 0) {
            caps.native.reason = "native requires OpenGL ES 3.1 or newer";
        } else if (preference == Backend::Slibs) {
            caps.native.reason = "native probe disabled by strict SLIBS preference";
        } else {
            auto native = state->native.configure(resolver, caps);
            if (native) native = state->native.probe();
            if (!native)
                caps.native.reason = std::move(native.error());
            else
                caps.native.available = true;
        }
        const bool native = preference != Backend::Slibs && caps.native.available;
        const bool slibs = preference != Backend::Native && caps.slibs.available;
        if (!native && !slibs) {
            state->release_gl();
            if (preference == Backend::Native)
                return std::unexpected("native: " + caps.native.reason);
            if (preference == Backend::Slibs) return std::unexpected("SLIBS: " + caps.slibs.reason);
            return std::unexpected(
                "native: " + caps.native.reason + "; SLIBS: " + caps.slibs.reason);
        }
        auto &scope = state->scope;
        scope.units.resize(
            std::max(native ? caps.native.inputs : 0, slibs ? caps.slibs.inputs : 0));
        scope.images.resize(native ? caps.native.outputs : 0);
        scope.outputs.resize(
            std::max(native ? caps.native.outputs : 0, slibs ? caps.slibs.outputs : 0));
        state_ = std::move(state);
        return {};
    }
    const Capabilities &Device::capabilities() const noexcept {
        static const Capabilities empty;
        return state_ ? state_->caps : empty;
    }
    Statistics Device::statistics() const noexcept {
        if (!state_) return {};
        auto stats = state_->stats;
        // Logical held bytes update atomically when Field ownership ends off-thread; physical
        // pool accounting settles on owner-thread drain.
        stats.live_bytes = state_->held_bytes.load(std::memory_order_relaxed);
        return stats;
    }
    bool Device::owns_texture(unsigned name) const noexcept {
        return state_ && state_->names.contains(name);
    }
    Result<void> Device::release() {
        if (!state_) return {};
        if (!state_->current())
            return std::unexpected(
                "release requires the owner context and thread; abandon on context loss");
        state_->drain_retirements();
        state_->release_gl();
        abandon();
        return {};
    }
    void Device::abandon() noexcept {
        if (!state_) return;
        for (auto &kernel : state_->kernels)
            if (kernel->gles2_executor) kernel->gles2_executor->abandon();
        state_->alive = false;
        state_.reset();
    }

    Result<Kernel> Device::prepare(const KernelDesc &desc) {
        if (!state_) return std::unexpected("compute device is not initialized");
        auto &state = *state_;
        if (auto entered = state.enter(); !entered)
            return std::unexpected(std::move(entered.error()));
        const auto find = std::ranges::find_if(
            state.kernels, [&](const auto &kernel) { return kernel->desc == desc; });
        if (find != state.kernels.end()) {
            Kernel result;
            result.state_ = state_;
            result.program_ = *find;
            return result;
        }
        if (auto common = validate_kernel(desc); !common)
            return std::unexpected(std::move(common.error()));
        for (const auto *list : {&desc.inputs, &desc.outputs}) {
            for (const auto &slot : *list) {
                if (!state.caps.formats[format_index(slot.type)])
                    return std::unexpected(
                        "kernel '" + desc.name +
                        "': field format is not framebuffer/transfer compatible for '" + slot.name +
                        "'");
            }
        }
        if (state.gles2) {
            // Device storage on ES2 is byte-exact packed unsigned only; a float
            // kernel could be planned but never bound to any allocatable field.
            for (const auto *list : {&desc.inputs, &desc.outputs, &desc.parameters})
                for (const auto &slot : *list)
                    if (slot.type.scalar != Element::Uint && list != &desc.parameters)
                        return std::unexpected("kernel '" + desc.name + "': binding '" + slot.name +
                                               "' is not an unsigned packed GLES 2.0 field");
            if (auto limit = candidate_limit(state.caps.slibs, desc); !limit.empty())
                return std::unexpected("kernel '" + desc.name + "': " + limit);
            auto plan = gles2_compute_plan(desc, Domain{}, state.caps.width, state.caps.height);
            if (!plan) return std::unexpected("kernel '" + desc.name + "': " + plan.error());
            if (auto change = state.can_change_program(); !change)
                return std::unexpected("kernel '" + desc.name + "': " + change.error());
            auto executor = std::make_shared<Gles2ComputeExecutor>();
            if (auto prepared = executor->prepare_gpu(*plan, state.caps.width, state.caps.height);
                !prepared)
                return std::unexpected("kernel '" + desc.name + "': " + prepared.error());
            auto program = std::make_shared<Program>();
            program->desc = desc;
            program->backend = Backend::Slibs;
            program->gles2 = true;
            program->gles2_executor = std::move(executor);
            state.kernels.push_back(program);
            ++state.stats.compiles;
            Kernel result;
            result.state_ = state_;
            result.program_ = std::move(program);
            return result;
        }
        std::string error;
        const auto validation =
            gl::compile_shader(GL_FRAGMENT_SHADER, kernel_source(desc, Backend::Slibs), error);
        if (!validation)
            return std::unexpected(
                "kernel '" + desc.name + "': ES 3.00 portability check: " + error);
        const auto try_backend = [&](Backend route) -> Result<GLuint> {
            const auto &stage = route == Backend::Native ? state.caps.native : state.caps.slibs;
            if (auto limit = candidate_limit(stage, desc); !limit.empty())
                return std::unexpected(std::move(limit));
            if (route == Backend::Native) return state.native.prepare(desc);
            if (auto formats = state.preflight_outputs(desc.outputs); !formats)
                return std::unexpected(std::move(formats.error()));
            return prepare_raster(desc, validation);
        };

        std::string fallback;
        Backend route = state.preference == Backend::Slibs ? Backend::Slibs : Backend::Native;
        auto compiled = try_backend(route);
        if (!compiled && state.preference == Backend::Auto) {
            fallback = std::move(compiled.error());
            route = Backend::Slibs;
            compiled = try_backend(route);
        }
        glDeleteShader(validation);
        if (!compiled) {
            const std::string route_label = route == Backend::Native ? "native: " : "SLIBS: ";
            return std::unexpected("kernel '" + desc.name +
                                   "': " + (fallback.empty() ? "" : "native: " + fallback + "; ") +
                                   route_label + compiled.error());
        }
        const auto locate = [&](GLuint name, bool loop) {
            Program::Linked linked{.name = name,
                .domain = glGetUniformLocation(name, "hc_domain"),
                .width = glGetUniformLocation(name, "hc_width")};
            linked.inputs.reserve(desc.inputs.size());
            for (const auto &input : desc.inputs)
                linked.inputs.push_back(
                    {glGetUniformLocation(name, sampler_name(input.name).c_str()),
                        glGetUniformLocation(name, size_name(input.name).c_str())});
            linked.parameters.reserve(desc.parameters.size());
            for (std::size_t i = 0; i < desc.parameters.size(); ++i)
                linked.parameters.push_back(glGetUniformLocation(name,
                    loop && i == desc.loop->counter ? "hc_loop_base"
                                                    : desc.parameters[i].name.c_str()));
            return linked;
        };
        auto program = std::make_shared<Program>();
        program->desc = desc;
        program->backend = route;
        program->fallback = std::move(fallback);
        auto linked = locate(*compiled, false);
        program->name = linked.name;
        program->domain = linked.domain;
        program->width = linked.width;
        program->inputs = std::move(linked.inputs);
        program->parameters = std::move(linked.parameters);
        if (desc.loop && route == Backend::Native) {
            // One workgroup shares each iteration's elements; four image units per pair.
            const auto &caps = state.caps;
            const unsigned local_size = std::min({caps.local_size[0], caps.invocations, 1024U});
            const auto images = 4 * desc.loop->feedback.size();
            if (images > caps.native.outputs || images > caps.native.combined_output_resources)
                program->loop_reason = "loop needs " + std::to_string(images) + " image units";
            else if (local_size < 64)
                program->loop_reason = "loop needs 64 invocations per workgroup";
            else if (auto loop = state.native.prepare_loop(desc, local_size); !loop)
                program->loop_reason = std::move(loop.error());
            else
                program->loop = locate(*loop, true);
        }
        state.kernels.push_back(program);
        ++state.stats.compiles;
        Kernel result;
        result.state_ = state_;
        result.program_ = std::move(program);
        return result;
    }
    Result<Batch> Device::begin(KernelSet kernels) {
        if (!state_) return std::unexpected("compute device is not initialized");
        auto &state = *state_;
        if (auto entered = state.enter(); !entered)
            return std::unexpected(std::move(entered.error()));
        if (kernels.empty())
            return std::unexpected("compute batch requires at least one prepared kernel");
        auto &scope = state.scope;
        scope.samplers = scope.native_outputs = scope.raster_outputs = 0;
        scope.uses_samplers = false;
        for (auto &unit : scope.units) unit.used = false;
        for (const Kernel &kernel : kernels) {
            if (!kernel.program_ || kernel.state_.lock() != state_)
                return std::unexpected("batch kernel belongs to another device generation");
            const auto &program = *kernel.program_;
            const auto input_count =
                program.gles2 ? program.desc.inputs.size() : program.inputs.size();
            scope.samplers = std::max(scope.samplers, static_cast<unsigned>(input_count));
            if (program.gles2) {
                for (unsigned i = 0; i < input_count; ++i) scope.units[i].used = true;
                scope.uses_samplers |= input_count != 0;
            }
            for (std::size_t i = 0; i < program.inputs.size(); ++i) {
                if (program.inputs[i].sampler < 0) continue;
                scope.units[i].used = true;
                scope.uses_samplers = true;
            }
            auto &count =
                program.backend == Backend::Native ? scope.native_outputs : scope.raster_outputs;
            count = std::max(count, static_cast<unsigned>(program.desc.outputs.size()));
            if (program.loop)
                count =
                    std::max(count, static_cast<unsigned>(4 * program.desc.loop->feedback.size()));
        }
        if (auto safe = state.can_change_program(); !safe)
            return std::unexpected(std::move(safe.error()));
        if (scope.raster_outputs && state.rectangles_active())
            return std::unexpected(
                "compute raster pass cannot borrow active EXT_window_rectangles state");
        // Drain the bounded GL error baseline once per exclusive batch.
        if (!gl::clear_preexisting_gl_errors())
            return std::unexpected(
                "driver GL error baseline could not be established before batch");
        state.drain_retirements();
        scope.program = integer(GL_CURRENT_PROGRAM);
        if (scope.uses_samplers) {
            scope.active_texture = integer(GL_ACTIVE_TEXTURE);
            for (unsigned i = 0; i < scope.samplers; ++i) {
                if (!scope.units[i].used) continue;
                glActiveTexture(GL_TEXTURE0 + i);
                scope.units[i] = {integer(GL_TEXTURE_BINDING_2D),
                    state.gles2 ? 0 : integer(GL_SAMPLER_BINDING),
                    true};
            }
        }
        if (scope.native_outputs)
            state.native.capture(std::span(scope.images).first(scope.native_outputs));
        if (scope.raster_outputs && !state.gles2) begin_raster(*state.raster, scope.raster_outputs);
        scope.gles2_inputs.resize(scope.samplers);
        scope.gles2_outputs.resize(scope.raster_outputs);
        scope.active = true;
        scope.faulted = false;
        Batch result;
        result.state_ = state_;
        return result;
    }
}  // namespace hyprimate::compute

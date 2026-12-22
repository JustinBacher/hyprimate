// Runtime execution half of P3 Phase C2/C3: one validated raster-only package
// pass drawn on a strict GLES 2.0 context from the sidecar-translated ESSL 1.00
// pair. ES 2.0-era entry points only; no glslang, no SPIRV-Cross, no GLES 3.x
// path. Named values are derived internally under the GlesRuntime.cpp
// conventions (frame_uniforms fill, BUILTINS type table, positional package
// parameters); every decline happens before the first caller-visible GL
// mutation, and the state a draw touches is restored exactly.

#include <algorithm>
#include <array>
#include <numeric>
#include <optional>
#include <utility>

#include "../compute/KernelSource.hpp"
#include "gl/Gles2Resources.hpp"
#include "shader/Gles2RasterExecution.hpp"
#include "shader/Gles2RasterTargets.hpp"
#include "shader/GlesBuiltinTable.hpp"
#include "shader/GlesRuntimePrivate.hpp"
#include "shader/GlesState.hpp"

namespace hyprimate::shader {
    namespace {
        // The generated default-quad contract: C2 lowers gl_VertexID to this
        // attribute (Gles2Compiler.hpp). The direct path draws exactly the
        // four-vertex strip the generated vertex stage expects.
        constexpr std::string_view K_VERTEX_ID_ATTRIBUTE = "a_vertex_id";

        // The generated default quad: p = ((id << 1) & 2, id & 2) for ids
        // 0..3 as one GL_TRIANGLE_STRIP (Package.hpp default_vertex).
        constexpr std::array<float, 4> K_QUAD_VERTEX_IDS = {0.0F, 1.0F, 2.0F, 3.0F};
        constexpr GLsizei K_QUAD_VERTEX_COUNT = 4;

        // The borrowed-texture contract: Source carries exactly these two.
        constexpr std::string_view K_SOURCE_SAMPLER = "hypr_source";
        constexpr std::string_view K_DESTINATION_SAMPLER = "hypr_destination";

        [[nodiscard]] std::string pass_prefix(const Pass &pass) {
            return "pass '" + pass.name + "': ";
        }

        // Mirrors the admission mapping in Gles2Runtime.cpp; every other name
        // fails closed as unavailable.
        bool required_extension_available(
            std::string_view extension, const gl::Gles2Capabilities &capabilities) noexcept {
            if (extension == "GL_OES_standard_derivatives")
                return capabilities.standard_derivatives.available;
            if (extension == "GL_EXT_shader_texture_lod")
                return capabilities.shader_texture_lod.available;
            if (extension == "GL_EXT_draw_buffers") return capabilities.draw_buffers.available;
            return false;
        }

        struct BlendSetup {
            bool enabled;
            GLenum equation;
            GLenum source;
            GLenum destination;
        };

        // GL_EXT_blend_minmax: the only ES2 route to the maximum equation.
        constexpr GLenum BLEND_MAX_EXT = 0x8008;

        [[nodiscard]] std::optional<BlendSetup> blend_setup(BlendMode mode, bool minmax) noexcept {
            switch (mode) {
                case BlendMode::None:
                    return BlendSetup{false, GL_FUNC_ADD, GL_ONE, GL_ZERO};
                case BlendMode::Premultiplied:
                    return BlendSetup{true, GL_FUNC_ADD, GL_ONE, GL_ONE_MINUS_SRC_ALPHA};
                case BlendMode::Additive:
                    return BlendSetup{true, GL_FUNC_ADD, GL_ONE, GL_ONE};
                case BlendMode::DestinationIn:
                    return BlendSetup{true, GL_FUNC_ADD, GL_ZERO, GL_SRC_ALPHA};
                case BlendMode::SourceIn:
                    return BlendSetup{true, GL_FUNC_ADD, GL_DST_ALPHA, GL_ZERO};
                case BlendMode::DestinationOver:
                    return BlendSetup{true, GL_FUNC_ADD, GL_ONE_MINUS_DST_ALPHA, GL_ONE};
                case BlendMode::Maximum:
                    if (!minmax) return std::nullopt;
                    return BlendSetup{true, BLEND_MAX_EXT, GL_ONE, GL_ONE};
            }
            return std::nullopt;
        }

        [[nodiscard]] std::string info_log(GLenum object,
            void (*query)(GLenum, GLenum, GLint *),
            void (*info)(GLenum, GLsizei, GLsizei *, GLchar *)) {
            GLint length = 0;
            query(object, GL_INFO_LOG_LENGTH, &length);
            std::string log(static_cast<std::size_t>(std::max(length, 0)), '\0');
            if (!log.empty()) {
                GLsizei written = 0;
                info(object, static_cast<GLsizei>(log.size()), &written, log.data());
                log.resize(static_cast<std::size_t>(written));
            }
            return log;
        }

        [[nodiscard]] std::expected<GLuint, std::string> compile_shader(
            GLenum stage, std::string_view source, const std::string &prefix) {
            const GLuint shader = glCreateShader(stage);
            if (shader == 0) return std::unexpected(prefix + "shader object creation failed");
            const GLchar *pointer = source.data();
            const GLint length = static_cast<GLint>(source.size());
            glShaderSource(shader, 1, &pointer, &length);
            glCompileShader(shader);
            GLint status = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
            if (status == GL_FALSE) {
                const std::string log = info_log(shader,
                    glGetShaderiv,
                    [](GLenum object, GLsizei max, GLsizei *len, GLchar *text) {
                        glGetShaderInfoLog(object, max, len, text);
                    });
                glDeleteShader(shader);
                return std::unexpected(prefix + "shader compilation failed:\n" + log);
            }
            return shader;
        }

        // Sets one plain uniform from the caller's value, mirroring the
        // runtime's set_value convention (GlesContinuationState.cpp): Float
        // reads numbers[0], Int and Bool read integer, vectors read numbers.
        void set_plain_uniform(GLint location, const Value &value) {
            switch (value.type) {
                case ValueType::Float:
                    glUniform1f(location, value.numbers[0]);
                    break;
                case ValueType::Int:
                    glUniform1i(location, value.integer);
                    break;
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

        // Parameter initial type -> required binding shape (VALUE_TYPES of
        // GlesProgram.cpp: Float/VecN float data, Int signed, Bool boolean).
        [[nodiscard]] bool parameter_type_matches(
            const Parameter &parameter, const Gles2SidecarBinding &binding) noexcept {
            if (binding.columns != 1) return false;
            switch (parameter.initial.type) {
                case ValueType::Float:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_FLOAT &&
                           binding.components == 1;
                case ValueType::Int:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER &&
                           binding.components == 1;
                case ValueType::Bool:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_BOOLEAN &&
                           binding.components == 1;
                case ValueType::Vec2:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_FLOAT &&
                           binding.components == 2;
                case ValueType::Vec3:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_FLOAT &&
                           binding.components == 3;
                case ValueType::Vec4:
                    return binding.scalar_type == HYPRIMATE_GLES2_SCALAR_FLOAT &&
                           binding.components == 4;
            }
            return false;
        }

        [[nodiscard]] std::string_view scalar_name(int32_t scalar_type) noexcept {
            switch (scalar_type) {
                case HYPRIMATE_GLES2_SCALAR_FLOAT:
                    return "float";
                case HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER:
                    return "int";
                case HYPRIMATE_GLES2_SCALAR_UNSIGNED_INTEGER:
                    return "uint";
                case HYPRIMATE_GLES2_SCALAR_BOOLEAN:
                    return "bool";
                default:
                    return "opaque";
            }
        }

        [[nodiscard]] std::string reflected_type(const Gles2SidecarBinding &binding) {
            return std::string{scalar_name(binding.scalar_type)} + " x " +
                   std::to_string(binding.components);
        }

    }  // namespace

    Gles2RasterPass::Gles2RasterPass(Gles2RasterPass &&other) noexcept
        : m_capabilities(other.m_capabilities),
          m_vertex_array_path(other.m_vertex_array_path),
          m_program_value2(other.m_program_value2),
          m_buffer_value2(other.m_buffer_value2),
          m_vertex_array_value2(other.m_vertex_array_value2),
          vertex_id_location(other.vertex_id_location),
          blend_enabled(other.blend_enabled),
          blend_equation(other.blend_equation),
          m_blend_source(other.m_blend_source),
          m_blend_destination(other.m_blend_destination),
          m_primitive(other.m_primitive),
          m_vertex_count_value2(other.m_vertex_count_value2),
          m_depth_test(other.m_depth_test),
          m_depth_clear(other.m_depth_clear),
          m_depth_write(other.m_depth_write),
          m_uses_environment(other.m_uses_environment),
          m_parameter_count(other.m_parameter_count),
          m_uniforms_value2(std::move(other.m_uniforms_value2)),
          m_samplers_value2(std::move(other.m_samplers_value2)),
          m_field_views(std::move(other.m_field_views)) {
        // The source must not release the stolen handles on destruction.
        other.m_program_value2 = 0;
        other.m_buffer_value2 = 0;
        other.m_vertex_array_value2 = 0;
    }

    Gles2RasterPass &Gles2RasterPass::operator=(Gles2RasterPass &&other) noexcept {
        if (this == &other) return *this;
        if (m_program_value2 != 0) glDeleteProgram(m_program_value2);
        if (m_buffer_value2 != 0) {
            const GLuint buffer = m_buffer_value2;
            glDeleteBuffers(1, &buffer);
        }
        gl::gles2_delete_vertex_array(m_capabilities, m_vertex_array_value2);
        m_capabilities = other.m_capabilities;
        m_vertex_array_path = other.m_vertex_array_path;
        m_program_value2 = other.m_program_value2;
        m_buffer_value2 = other.m_buffer_value2;
        m_vertex_array_value2 = other.m_vertex_array_value2;
        vertex_id_location = other.vertex_id_location;
        blend_enabled = other.blend_enabled;
        blend_equation = other.blend_equation;
        m_blend_source = other.m_blend_source;
        m_blend_destination = other.m_blend_destination;
        m_primitive = other.m_primitive;
        m_vertex_count_value2 = other.m_vertex_count_value2;
        m_depth_test = other.m_depth_test;
        m_depth_clear = other.m_depth_clear;
        m_depth_write = other.m_depth_write;
        m_uses_environment = other.m_uses_environment;
        m_parameter_count = other.m_parameter_count;
        m_uniforms_value2 = std::move(other.m_uniforms_value2);
        m_samplers_value2 = std::move(other.m_samplers_value2);
        m_field_views = std::move(other.m_field_views);
        other.m_program_value2 = 0;
        other.m_buffer_value2 = 0;
        other.m_vertex_array_value2 = 0;
        return *this;
    }

    Gles2RasterPass::~Gles2RasterPass() {
        if (m_program_value2 != 0) glDeleteProgram(m_program_value2);
        if (m_buffer_value2 != 0) {
            const GLuint buffer = m_buffer_value2;
            glDeleteBuffers(1, &buffer);
        }
        gl::gles2_delete_vertex_array(m_capabilities, m_vertex_array_value2);
    }

    void Gles2RasterPass::abandon() noexcept {
        m_program_value2 = 0;
        m_buffer_value2 = 0;
        m_vertex_array_value2 = 0;
    }

    std::expected<Gles2RasterPass, std::string> Gles2RasterPass::prepare(
        const gl::Gles2Capabilities &capabilities,
        const Package &package,
        const Pass &pass,
        const Gles2SidecarOutcome &vertex,
        const Gles2SidecarOutcome &fragment,
        std::span<const GLuint> volume_textures,
        std::span<const SampledFieldView> field_views) {
        const std::string prefix = pass_prefix(pass);
        if (!capabilities.is_es2_context())
            return std::unexpected(std::string{"context is not an OpenGL ES 2.0 context"});
        if (!vertex.admitted() || !fragment.admitted())
            return std::unexpected(prefix + "both stages must be sidecar-admitted: " +
                                   (vertex.admitted() ? fragment.reason : vertex.reason));
        if (pass.compute)
            return std::unexpected(prefix + "compute passes are not direct raster draws");
        if (pass.transform_feedback)
            return std::unexpected(prefix + "transform feedback is not a direct raster draw");
        if (!pass.kernel.empty() || !pass.cpu.empty() || !pass.cpu_parameters.empty())
            return std::unexpected(prefix + "CPU-driven passes are not direct raster draws");
        if (!pass.blocks.empty())
            return std::unexpected(prefix +
                                   "uniform blocks require binding state the direct "
                                   "raster path does not own");
        if (pass.workspace_items != WorkspaceItems::None)
            return std::unexpected(prefix + "workspace item passes are not direct raster draws");
        // Static mesh admission: a referenced package Mesh must carry no
        // attributes, no indices, no instancing and no draw-count parameter;
        // its count must be a whole number of primitives. pass.mesh < 0 keeps
        // the generated default-quad contract unchanged.
        GLenum primitive = GL_TRIANGLE_STRIP;
        GLsizei vertex_count = K_QUAD_VERTEX_COUNT;
        std::vector<float> vertex_ids(K_QUAD_VERTEX_IDS.begin(), K_QUAD_VERTEX_IDS.end());
        if (pass.mesh >= 0) {
            const std::size_t meshIndex = static_cast<std::size_t>(pass.mesh);
            if (meshIndex >= package.meshes.size())
                return std::unexpected(prefix + "pass references a mesh outside the package");
            const Mesh &mesh = package.meshes[meshIndex];
            if (!mesh.attributes.empty())
                return std::unexpected(prefix + "mesh has vertex attributes");
            if (!mesh.indices.empty() || mesh.index_stream)
                return std::unexpected(
                    prefix + "indexed meshes are outside the GLES 2.0 direct raster path");
            if (mesh.instances != 1)
                return std::unexpected(
                    prefix + "instanced meshes are outside the GLES 2.0 direct raster path");
            if (mesh.draw_count_parameter >= 0 || mesh.draw_instances_parameter >= 0)
                return std::unexpected(
                    prefix + "draw-count meshes are outside the GLES 2.0 direct raster path");
            if (mesh.count == 0) return std::unexpected(prefix + "mesh declares no vertices");
            const std::uint32_t perPrimitive = mesh.primitive == Primitive::Triangles ? 3U
                                               : mesh.primitive == Primitive::Lines   ? 2U
                                                                                      : 1U;
            if (mesh.count % perPrimitive != 0)
                return std::unexpected(prefix + "mesh does not contain complete primitives");
            switch (mesh.primitive) {
                case Primitive::Points:
                    primitive = GL_POINTS;
                    break;
                case Primitive::Lines:
                    primitive = GL_LINES;
                    break;
                case Primitive::Triangles:
                    primitive = GL_TRIANGLES;
                    break;
                case Primitive::TriangleStrip:
                    primitive = GL_TRIANGLE_STRIP;
                    break;
            }
            vertex_count = static_cast<GLsizei>(mesh.count);
            vertex_ids.assign(mesh.count, 0.0F);
            std::iota(vertex_ids.begin(), vertex_ids.end(), 0.0F);
        }
        // Depth contract: the validator guarantees Less/LessEqual with a
        // private depth_attachment or final-output depth; the mask follows
        // depth_attachment->write (default true) and clear follows its clear
        // flag (default: the pass color clear).
        const DepthTest depthTest = pass.depth_test;
        bool depth_clear = false, depth_write = true;
        if (depthTest != DepthTest::Disabled) {
            depth_write = pass.depth_attachment ? pass.depth_attachment->write : true;
            depth_clear = pass.depth_attachment ? pass.depth_attachment->clear : pass.clear;
        }
        if (!capabilities.fragment_highp_float)
            return std::unexpected(prefix +
                                   "fragment highp float is unsupported "
                                   "(GL_FRAGMENT_PRECISION_HIGH / "
                                   "glGetShaderPrecisionFormat)");
        for (const Gles2SidecarOutcome *outcome : {&vertex, &fragment}) {
            for (const auto &extension : outcome->required_extensions) {
                if (!required_extension_available(extension, capabilities))
                    return std::unexpected(prefix + "missing extension " + extension);
            }
        }

        // The generated default-quad contract: exactly one float vertex-id
        // attribute on the vertex stage, none on the fragment stage.
        if (std::any_of(fragment.bindings.begin(),
                fragment.bindings.end(),
                [](const Gles2SidecarBinding &binding) {
                    return binding.kind == Gles2SidecarBindingKind::Attribute;
                }))
            return std::unexpected(
                prefix + "the fragment stage must not reflect vertex attributes");

        std::vector<const Gles2SidecarBinding *> attribute_bindings;
        std::vector<const Gles2SidecarBinding *> uniform_bindings;
        std::vector<const Gles2SidecarBinding *> sampler_bindings;
        for (const auto *outcome : {&vertex, &fragment}) {
            for (const auto &binding : outcome->bindings) {
                switch (binding.kind) {
                    case Gles2SidecarBindingKind::Attribute:
                        attribute_bindings.push_back(&binding);
                        break;
                    case Gles2SidecarBindingKind::Uniform:
                        uniform_bindings.push_back(&binding);
                        break;
                    case Gles2SidecarBindingKind::Sampler:
                        sampler_bindings.push_back(&binding);
                        break;
                }
            }
        }
        if (attribute_bindings.size() != 1 ||
            attribute_bindings[0]->name != K_VERTEX_ID_ATTRIBUTE) {
            return std::unexpected(attribute_bindings.empty()
                                       ? prefix +
                                             "the vertex stage does not follow the generated "
                                             "default quad contract (no vertex-id attribute)"
                                       : prefix +
                                             "the direct raster path supports only the generated "
                                             "vertex-id attribute: " +
                                             attribute_bindings[0]->name);
        }
        const Gles2SidecarBinding &vertex_id = *attribute_bindings[0];
        if (vertex_id.scalar_type != HYPRIMATE_GLES2_SCALAR_FLOAT || vertex_id.components != 1 ||
            vertex_id.array_size != 1)
            return std::unexpected(prefix +
                                   "the generated vertex-id attribute must be one "
                                   "float component");
        const auto samplerSource = [&](std::string_view name) -> std::optional<Ref> {
            if (name == K_SOURCE_SAMPLER) return Ref{ResourceKind::Source};
            if (name == K_DESTINATION_SAMPLER) return Ref{ResourceKind::Destination};
            const auto input = std::ranges::find(pass.inputs, name, &Binding::name);
            if (input == pass.inputs.end() || (input->resource.kind != ResourceKind::Texture &&
                                                  input->resource.kind != ResourceKind::Source))
                return std::nullopt;
            return input->resource;
        };
        const auto volumeTexture = [&](Ref ref) -> GLuint {
            if (ref.kind != ResourceKind::Texture || ref.index >= volume_textures.size()) return 0;
            return volume_textures[ref.index];
        };
        // Typed sampled-field views: one record per admitted packed uint field
        // sampler, matched to the reflected sampler by NAME (hc_tex_<alias>).
        // Validated in full before any active sampler is admitted.
        const auto findFieldView = [&](std::string_view name) -> const SampledFieldView * {
            const auto found = std::ranges::find_if(
                field_views, [&](const SampledFieldView &view) { return view.name == name; });
            return found == field_views.end() ? nullptr : &*found;
        };
        for (const auto &view : field_views) {
            if (!view.texture)
                return std::unexpected(
                    prefix + "sampled field view " + view.name + " carries a zero texture");
            if (!view.logical.width || !view.logical.height)
                return std::unexpected(
                    prefix + "sampled field view " + view.name + " has a zero logical extent");
            if (!view.physical.width || !view.physical.height)
                return std::unexpected(
                    prefix + "sampled field view " + view.name + " has a zero physical extent");
            if (view.lanes < 1 || view.lanes > 4)
                return std::unexpected(
                    prefix + "sampled field view " + view.name + " has a lane count outside 1..4");
            if (view.physical.width != view.logical.width * view.lanes)
                return std::unexpected(prefix + "sampled field view " + view.name +
                                       " has a physical width that is not logical width * lanes");
        }

        for (const auto *binding : sampler_bindings) {
            const bool isField = findFieldView(binding->name) != nullptr;
            if (isField) {
                // A view admits only a field-kind sampler: never a borrowed or
                // package-input one.
                if (samplerSource(binding->name))
                    return std::unexpected(prefix + "sampled field view " + binding->name +
                                           " matches a non-field sampler");
                continue;
            }
            if (!samplerSource(binding->name))
                return std::unexpected(prefix + "unsupported GLES 2.0 sampler: " + binding->name);
        }
        const auto findSamplerBinding = [&](std::string_view name) -> const Gles2SidecarBinding * {
            const auto found = std::find_if(sampler_bindings.begin(),
                sampler_bindings.end(),
                [&](const Gles2SidecarBinding *binding) { return binding->name == name; });
            return found == sampler_bindings.end() ? nullptr : *found;
        };

        // Classify every uniform before touching GL: builtin table, package
        // parameter, derived texture size, lowered uint32.
        Gles2RasterPass prepared;
        prepared.m_capabilities = capabilities;
        prepared.m_parameter_count = package.parameters.size();
        prepared.m_field_views.assign(field_views.begin(), field_views.end());
        prepared.m_uses_environment = package.environment.used();
        const bool minmax = capabilities.blend_minmax.available;
        const auto blend = blend_setup(pass.blend, minmax);
        if (!blend)
            return std::unexpected(
                prefix + "blend mode is outside the GLES 2.0 direct raster path");
        prepared.blend_enabled = blend->enabled;
        prepared.blend_equation = blend->equation;
        prepared.m_blend_source = blend->source;
        prepared.m_blend_destination = blend->destination;
        prepared.m_primitive = primitive;
        prepared.m_vertex_count_value2 = vertex_count;
        prepared.m_depth_test = depthTest;
        prepared.m_depth_clear = depth_clear;
        prepared.m_depth_write = depth_write;

        for (const auto *binding : uniform_bindings) {
            const std::string_view name = binding->name;
            if (binding->array_size > 1)
                return std::unexpected(
                    prefix + "uniform arrays are not direct raster uniforms: " + std::string{name});
            const int32_t role = binding->role;
            if (role == HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE) {
                const Gles2SidecarBinding *source = findSamplerBinding(binding->source.c_str());
                if (source == nullptr)
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " names no reflected sampler");
                if (binding->scalar_type != HYPRIMATE_GLES2_SCALAR_FLOAT ||
                    binding->components != 2)
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " has reflected type " + reflected_type(*binding) +
                                           ", expected float x 2");
                if (const auto *view = findFieldView(source->name)) {
                    UniformSlot slot;
                    slot.name = std::string{name};
                    slot.field_texsize = view->logical;
                    prepared.m_uniforms_value2.push_back(std::move(slot));
                    continue;
                }
                const Ref sampled = *samplerSource(source->name);
                if (sampled.kind == ResourceKind::Destination || volumeTexture(sampled))
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " needs a 2D input with a known extent");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.tex_source = sampled;
                prepared.m_uniforms_value2.push_back(std::move(slot));
                continue;
            }
            if (role == HYPRIMATE_GLES2_ROLE_LOWERED_UINT32) {
                if (binding->components > 1)
                    return std::unexpected(prefix +
                                           "uint32 vector emulation is not supported by "
                                           "the direct raster path: " +
                                           std::string{name});
                const auto parameter =
                    std::ranges::find(package.parameters, name, &Parameter::name);
                if (parameter == package.parameters.end())
                    return std::unexpected(prefix + "uint32 uniform " + std::string{name} +
                                           " is not a package parameter");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.parameter_type = parameter->initial.type;
                slot.parameter =
                    static_cast<std::size_t>(parameter - package.parameters.begin()) + 1;
                slot.lowered_uint = true;
                prepared.m_uniforms_value2.push_back(std::move(slot));
                continue;
            }
            // Packed field logical-size uniform: hc_size_<alias> carries the
            // field's logical extent, matched by NAME to the declared field
            // input — the same contract the GLES 3.0 path serves via
            // field_size(). The sidecar reflects it as a plain declared
            // uniform, so the role-based TEXTURE_SIZE branch never sees it.
            {
                const auto fieldTarget =
                    std::ranges::find_if(pass.inputs, [&](const Binding &input) {
                        return input.resource.kind == ResourceKind::Field &&
                               name == packed_field_size_name(input.name);
                    });
                if (fieldTarget != pass.inputs.end()) {
                    const auto *view = findFieldView(packed_field_sampler_name(fieldTarget->name));
                    if (view == nullptr)
                        return std::unexpected(prefix + "field size uniform " + std::string{name} +
                                               " has no sampled field view");
                    if (binding->scalar_type != HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER ||
                        binding->components != 3)
                        return std::unexpected(prefix + "field size uniform " + std::string{name} +
                                               " has reflected type " + reflected_type(*binding) +
                                               ", expected int x 3");
                    UniformSlot slot;
                    slot.name = std::string{name};
                    slot.field_extent = view->logical;
                    prepared.m_uniforms_value2.push_back(std::move(slot));
                    continue;
                }
                // An hc_size_<alias> uniform with no declared Field input of
                // that alias is a reflected helper the package never declared:
                // decline precisely instead of falling through to the generic
                // builtin/parameter miss. Only the hc_size_ shape declines; an
                // unrelated uniform keeps the normal builtin/parameter path.
                if (name.starts_with(compute::detail::SIZE_PREFIX))
                    return std::unexpected(prefix + "field size uniform " + std::string{name} +
                                           " has no bound field input");
            }
            if (const gles_detail::BuiltinUniformSpec *spec =
                    gles_detail::find_builtin_uniform(name)) {
                if (binding->scalar_type != spec->scalar_type ||
                    binding->components != spec->components || binding->columns != spec->columns)
                    return std::unexpected(
                        prefix + std::string{name} + " does not match the builtin uniform type");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.builtin = spec->slot + 1;
                prepared.m_uniforms_value2.push_back(std::move(slot));
                continue;
            }
            const auto parameter = std::ranges::find(package.parameters, name, &Parameter::name);
            if (parameter != package.parameters.end()) {
                if (!parameter_type_matches(*parameter, *binding))
                    return std::unexpected(
                        prefix + std::string{name} + " does not match the package parameter type");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.parameter_type = parameter->initial.type;
                slot.parameter =
                    static_cast<std::size_t>(parameter - package.parameters.begin()) + 1;
                prepared.m_uniforms_value2.push_back(std::move(slot));
                continue;
            }
            return std::unexpected(prefix + "uniform " + std::string{name} +
                                   " is neither a served builtin nor a package parameter");
        }

        GLint max_vertex_attribs = 0;
        glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &max_vertex_attribs);
        if (max_vertex_attribs <= 0 ||
            vertex_id.location >= static_cast<std::uint32_t>(max_vertex_attribs))
            return std::unexpected(
                prefix + "vertex-id attribute location exceeds GL_MAX_VERTEX_ATTRIBS");

        GLuint shaders[2] = {0, 0};
        const auto cleanup = [&prepared] {
            if (prepared.m_program_value2 != 0) {
                glDeleteProgram(prepared.m_program_value2);
                prepared.m_program_value2 = 0;
            }
            if (prepared.m_buffer_value2 != 0) {
                const GLuint buffer = prepared.m_buffer_value2;
                glDeleteBuffers(1, &buffer);
                prepared.m_buffer_value2 = 0;
            }
            gl::gles2_delete_vertex_array(prepared.m_capabilities, prepared.m_vertex_array_value2);
            prepared.m_vertex_array_value2 = 0;
        };

        if (auto shader = compile_shader(GL_VERTEX_SHADER, vertex.source, prefix); !shader) {
            return std::unexpected(shader.error());
        } else {
            shaders[0] = *shader;
        }
        // On a single-level linear grid, normalized texel centres can round
        // toward a neighbour. Use nearest minification for integer fetches
        // and linear magnification for filtered reads. Opposite LOD biases
        // span a 4096:1 footprint without requiring mipmaps or an ES3 sampler.
        std::string grid_defines;
        for (const auto &input : pass.inputs) {
            if (input.resource.kind != ResourceKind::Texture) continue;
            const auto &texture = package.textures[input.resource.index];
            const auto bias = "hypr_grid_bias_" + input.name;
            if (texture.first_owner_extent && texture.linear &&
                fragment.source.contains("#ifndef " + bias + "\n"))
                grid_defines += "#define " + bias + " 12.0\n";
        }
        auto fragment_source = fragment.source;
        if (!grid_defines.empty())
            fragment_source.insert(fragment_source.find('\n') + 1, grid_defines);
        if (auto shader = compile_shader(GL_FRAGMENT_SHADER, fragment_source, prefix); !shader) {
            glDeleteShader(shaders[0]);
            return std::unexpected(shader.error());
        } else {
            shaders[1] = *shader;
        }

        prepared.m_program_value2 = glCreateProgram();
        if (prepared.m_program_value2 == 0) {
            glDeleteShader(shaders[0]);
            glDeleteShader(shaders[1]);
            return std::unexpected(prefix + "program object creation failed");
        }
        glAttachShader(prepared.m_program_value2, shaders[0]);
        glAttachShader(prepared.m_program_value2, shaders[1]);
        glBindAttribLocation(prepared.m_program_value2, vertex_id.location, vertex_id.name.c_str());
        glLinkProgram(prepared.m_program_value2);
        glDeleteShader(shaders[0]);
        glDeleteShader(shaders[1]);
        GLint link_status = GL_FALSE;
        glGetProgramiv(prepared.m_program_value2, GL_LINK_STATUS, &link_status);
        if (link_status == GL_FALSE) {
            const std::string log = info_log(prepared.m_program_value2,
                glGetProgramiv,
                [](GLenum object, GLsizei max, GLsizei *len, GLchar *text) {
                    glGetProgramInfoLog(object, max, len, text);
                });
            cleanup();
            return std::unexpected(prefix + "program link failed:\n" + log);
        }

        // Locations resolve now; the coverage gates below are only decidable
        // against the linked program. A decline here deletes our own objects
        // and never binds anything, so caller state is untouched.
        const GLint actualVertexId =
            glGetAttribLocation(prepared.m_program_value2, vertex_id.name.c_str());
        if (actualVertexId < 0 || actualVertexId != static_cast<GLint>(vertex_id.location)) {
            cleanup();
            return std::unexpected(
                prefix + "vertex-id attribute location did not bind to reflected slot");
        }
        prepared.vertex_id_location = actualVertexId;
        for (auto &slot : prepared.m_uniforms_value2) {
            slot.location = glGetUniformLocation(prepared.m_program_value2, slot.name.c_str());
            if (slot.location < 0) continue;
            if (slot.builtin != 0) {
                const bool physical =
                    package.window_lifecycle && (slot.builtin - 1 == BuiltinPhysicalOrigin ||
                                                    slot.builtin - 1 == BuiltinPhysicalSource);
                if (const auto gate = gles_detail::gate_builtin_uniform(
                        slot.builtin - 1, package, pass, !physical, prefix, slot.name);
                    !gate) {
                    cleanup();
                    return std::unexpected(gate.error());
                }
            }
        }
        for (const auto *binding : sampler_bindings) {
            if (std::ranges::find(prepared.m_samplers_value2, binding->name, &SamplerSlot::name) !=
                prepared.m_samplers_value2.end())
                continue;
            const auto ref = samplerSource(binding->name);
            const GLint nativeLocation = ref && volumeTexture(*ref)
                                             ? glGetUniformLocation(prepared.m_program_value2,
                                                   ("hypr_volume_native_" + binding->name).c_str())
                                             : -1;
            const GLint location =
                nativeLocation >= 0
                    ? nativeLocation
                    : glGetUniformLocation(prepared.m_program_value2, binding->name.c_str());
            if (location < 0) continue;  // linker-stripped: no unit is assigned
            if (prepared.m_samplers_value2.size() == gles_detail::MAX_SHADER_SAMPLERS) {
                cleanup();
                return std::unexpected(prefix + "too many active GLES 2.0 samplers");
            }
            SamplerSlot slot;
            slot.name = binding->name;
            slot.location = location;
            slot.unit = static_cast<GLuint>(prepared.m_samplers_value2.size());
            if (findFieldView(binding->name)) {
                slot.field_view = static_cast<std::size_t>(
                    std::ranges::find(
                        prepared.m_field_views, binding->name, &SampledFieldView::name) -
                    prepared.m_field_views.begin());
            } else {
                slot.source = *samplerSource(binding->name);
                slot.volume = volumeTexture(slot.source);
                slot.native_volume = nativeLocation >= 0;
                slot.grid_fetch =
                    grid_defines.contains("#define hypr_grid_bias_" + binding->name + " ");
                slot.borrows_sampling_scope = slot.source.kind != ResourceKind::Texture;
            }
            prepared.m_samplers_value2.push_back(std::move(slot));
        }
        GLint previous_program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        GLint previous_buffer = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_buffer);

        glUseProgram(prepared.m_program_value2);
        for (const auto &sampler : prepared.m_samplers_value2) {
            glUniform1i(sampler.location, static_cast<GLint>(sampler.unit));
        }

        glGenBuffers(1, &prepared.m_buffer_value2);
        if (prepared.m_buffer_value2 == 0) {
            glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
            glUseProgram(previous_program);
            cleanup();
            return std::unexpected(prefix + "vertex buffer generation failed");
        }
        glBindBuffer(GL_ARRAY_BUFFER, prepared.m_buffer_value2);
        glBufferData(GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(vertex_ids.size() * sizeof(float)),
            vertex_ids.data(),
            GL_STATIC_DRAW);

        prepared.m_vertex_array_path = gl::select_gles2_vertex_path(capabilities) ==
                                       gl::Gles2VertexSourcePath::VertexArrayObject;
        if (prepared.m_vertex_array_path) {
            prepared.m_vertex_array_value2 = gl::gles2_generate_vertex_array(capabilities);
            if (prepared.m_vertex_array_value2 == 0) {
                glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
                glUseProgram(previous_program);
                cleanup();
                return std::unexpected(prefix + "vertex array generation failed");
            }
            const gl::Gles2VertexArrayScope scope(capabilities, prepared.m_vertex_array_value2);
            glEnableVertexAttribArray(prepared.vertex_id_location);
            glVertexAttribPointer(prepared.vertex_id_location, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
        }

        glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
        glUseProgram(previous_program);
        return prepared;
    }

    bool Gles2RasterPass::uses_destination() const noexcept {
        return std::ranges::any_of(m_samplers_value2,
            [](const auto &sampler) { return sampler.source.kind == ResourceKind::Destination; });
    }

    std::expected<void, std::string> Gles2RasterPass::draw(const Frame &frame,
        const Source &source,
        const Target &target,
        const Values &values,
        const Gles2RasterTargets *resources,
        const Gles2DrawContext &context) const {
        const auto sampledTexture = [&](const SamplerSlot &slot) -> GLuint {
            if (slot.field_view) return m_field_views[*slot.field_view].texture;
            if (slot.volume) return slot.volume;
            if (slot.source.kind == ResourceKind::Source) return source.texture;
            if (slot.source.kind == ResourceKind::Destination) return source.destination_texture;
            return resources ? resources->texture(slot.source) : 0;
        };
        const auto sampledExtent = [&](Ref ref) {
            return ref.kind == ResourceKind::Source
                       ? gles_detail::Extent{source.width, source.height}
                       : (resources ? resources->texture_extent(ref.index) : gles_detail::Extent{});
        };
        // Every check below runs before the first GL call of the draw.
        if (values.size() != m_parameter_count)
            return std::unexpected(
                "resolved values must match the package parameters "
                "positionally: got " +
                std::to_string(values.size()) + ", expected " + std::to_string(m_parameter_count));
        if (!target.clips.empty())
            return std::unexpected("clip submissions are outside the direct raster path");
        if (target.private_clip || target.final_viewport)
            return std::unexpected("clipped or mapped targets are outside the direct raster path");
        for (const auto &slot : m_uniforms_value2) {
            if (slot.location < 0 || slot.parameter == 0) continue;
            const Value &value = values[slot.parameter - 1];
            const bool matches = slot.lowered_uint ? value.type == ValueType::Int
                                                   : value.type == slot.parameter_type;
            if (!matches)
                return std::unexpected(
                    "uniform " + slot.name + ": value type does not match the package parameter");
        }
        for (const auto &sampler : m_samplers_value2) {
            const GLuint texture = sampledTexture(sampler);
            if (!texture || texture == target.texture)
                return std::unexpected("missing or aliased GLES 2.0 sampler " + sampler.name);
        }
        for (const auto &slot : m_uniforms_value2) {
            if (slot.location < 0) continue;
            if (!slot.tex_source) continue;
            const auto extent = sampledExtent(*slot.tex_source);
            if (!extent.width || !extent.height)
                return std::unexpected(slot.name + " needs a positive sampled extent");
        }

        // Save exactly the state the draw touches.
        GLint previous_program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        GLint previous_active_texture = 0;
        if (!m_samplers_value2.empty()) glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
        GLint previous_buffer = 0;
        const bool culling = glIsEnabled(GL_CULL_FACE) == GL_TRUE;
        const bool blending = glIsEnabled(GL_BLEND) == GL_TRUE;
        const bool blend = blend_enabled || target.composite;
        GLint blend_source = 0, blend_destination = 0, blend_source_alpha = 0;
        GLint blend_destination_alpha = 0, blend_equation_rgb = 0, blend_equation_alpha = 0;
        if (blend) {
            glGetIntegerv(GL_BLEND_SRC_RGB, &blend_source);
            glGetIntegerv(GL_BLEND_DST_RGB, &blend_destination);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_source_alpha);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_destination_alpha);
            glGetIntegerv(GL_BLEND_EQUATION_RGB, &blend_equation_rgb);
            glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blend_equation_alpha);
        }
        const GLboolean priorDepthTest = glIsEnabled(GL_DEPTH_TEST) == GL_TRUE ? GL_TRUE : GL_FALSE;
        GLint prior_depth_func = 0;
        GLboolean prior_depth_mask = GL_TRUE;
        GLfloat prior_depth_clear = 0;
        if (m_depth_test != DepthTest::Disabled) {
            glGetIntegerv(GL_DEPTH_FUNC, &prior_depth_func);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &prior_depth_mask);
            glGetFloatv(GL_DEPTH_CLEAR_VALUE, &prior_depth_clear);
        }
        // A disabled array still has its own pointer descriptor and buffer binding.
        GLint prior_enabled = 0, prior_attrib_buffer = 0;
        GLint prior_size = 0, prior_stride = 0, prior_type = 0, prior_normalized = 0;
        void *prior_pointer = nullptr;
        if (!m_vertex_array_path) {
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_buffer);
            glGetVertexAttribiv(vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prior_enabled);
            glGetVertexAttribiv(
                vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &prior_attrib_buffer);
            glGetVertexAttribiv(vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_SIZE, &prior_size);
            glGetVertexAttribiv(vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_TYPE, &prior_type);
            glGetVertexAttribiv(vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &prior_stride);
            glGetVertexAttribiv(
                vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &prior_normalized);
            glGetVertexAttribPointerv(
                vertex_id_location, GL_VERTEX_ATTRIB_ARRAY_POINTER, &prior_pointer);
        }

        glUseProgram(m_program_value2);
        const WorkspaceSceneInputs *scene = source.workspace_scene;
        const std::optional<IsolatedSnapshotSampling> &snapshot = source.snapshot_sampling;
        const EnvironmentInputs &environment = source.environment;
        for (const auto &slot : m_uniforms_value2) {
            if (slot.location < 0) continue;
            if (slot.field_extent) {
                glUniform3i(slot.location,
                    static_cast<GLint>(slot.field_extent->width),
                    static_cast<GLint>(slot.field_extent->height),
                    1);
                continue;
            }
            if (slot.field_texsize) {
                glUniform2f(slot.location,
                    static_cast<GLfloat>(slot.field_texsize->width),
                    static_cast<GLfloat>(slot.field_texsize->height));
                continue;
            }
            if (slot.tex_source) {
                const auto extent = sampledExtent(*slot.tex_source);
                glUniform2f(slot.location,
                    static_cast<GLfloat>(extent.width),
                    static_cast<GLfloat>(extent.height));
                continue;
            }
            if (slot.builtin != 0) {
                switch (slot.builtin - 1) {
                    case BuiltinProgress:
                        glUniform1f(slot.location, frame.progress);
                        break;
                    case BuiltinElapsed:
                        glUniform1f(slot.location, frame.elapsed);
                        break;
                    case BuiltinDelta:
                        glUniform1f(slot.location, frame.delta);
                        break;
                    case BuiltinDuration:
                        glUniform1f(slot.location, frame.duration);
                        break;
                    case BuiltinScale:
                        glUniform1f(slot.location, frame.scale);
                        break;
                    case BuiltinSizeXY:
                        glUniform2f(slot.location, frame.width, frame.height);
                        break;
                    case BuiltinTargetSize:
                        glUniform2f(slot.location,
                            static_cast<GLfloat>(target.width),
                            static_cast<GLfloat>(target.height));
                        break;
                    case BuiltinPointer:
                        glUniform2f(slot.location, frame.pointer_x, frame.pointer_y);
                        break;
                    case BuiltinSourceUV:
                        glUniform4fv(slot.location, 1, source.uv.data());
                        break;
                    case BuiltinDomain:
                        glUniform4fv(slot.location, 1, target.domain.data());
                        break;
                    case BuiltinEventID:
                        glUniform1i(slot.location, static_cast<GLint>(frame.event));
                        break;
                    case BuiltinPointerValid:
                        glUniform1i(slot.location, frame.pointer_valid);
                        break;
                    case BuiltinFullscreen:
                        glUniform1i(slot.location, frame.fullscreen);
                        break;
                    case BuiltinSeed:
                        glUniform4fv(slot.location, 1, context.seed.data());
                        break;
                    case BuiltinIteration:
                        glUniform1i(slot.location, static_cast<GLint>(context.iteration));
                        break;
                    case BuiltinIterations:
                        glUniform1i(slot.location, static_cast<GLint>(context.iterations));
                        break;
                    case BuiltinDestinationUV:
                        glUniform4fv(slot.location, 1, source.destination_uv.data());
                        break;
                    case BuiltinGeometry:
                        glUniform4fv(slot.location, 1, frame.geometry.data());
                        break;
                    case BuiltinPreviousGeometry:
                        glUniform4fv(slot.location, 1, frame.previous_geometry.data());
                        break;
                    case BuiltinVelocity:
                        glUniform4fv(slot.location, 1, frame.velocity.data());
                        break;
                    case BuiltinDirection:
                        glUniform1f(slot.location, frame.direction);
                        break;
                    case BuiltinHeld:
                        glUniform1i(slot.location, frame.held);
                        break;
                    case BuiltinSettling:
                        glUniform1i(slot.location, frame.settling);
                        break;
                    case BuiltinBlurMask:
                        glUniform1i(slot.location, target.blur_mask);
                        break;
                    case BuiltinWindowRounding:
                        glUniform1f(slot.location, target.window_rounding.max());
                        break;
                    case BuiltinWindowRadii:
                        glUniform4f(slot.location,
                            target.window_rounding.top_left,
                            target.window_rounding.top_right,
                            target.window_rounding.bottom_right,
                            target.window_rounding.bottom_left);
                        break;
                    case BuiltinWindowRoundingPower:
                        glUniform1f(slot.location, target.window_rounding_power);
                        break;
                    case BuiltinWindowBody:
                        glUniform4fv(slot.location, 1, frame.window_body.data());
                        break;
                    case BuiltinWindowGoalBody:
                        glUniform4fv(slot.location, 1, frame.window_goal_body.data());
                        break;
                    case BuiltinWindowCursor:
                        glUniform2fv(slot.location, 1, frame.window_cursor.data());
                        break;
                    case BuiltinWindowCursorValid:
                        glUniform1i(slot.location, frame.window_cursor_valid);
                        break;
                    case BuiltinDragVelocity:
                        glUniform2fv(slot.location, 1, frame.drag_velocity.data());
                        break;
                    case BuiltinDragVelocityValid:
                        glUniform1i(slot.location, frame.drag_velocity_valid);
                        break;
                    case BuiltinLowerSceneAvailable:
                        glUniform1i(slot.location, source.lower_scene != 0 && !target.blur_mask);
                        break;
                    case BuiltinLowerSceneUV:
                        glUniform4fv(slot.location, 1, source.lower_scene_uv.data());
                        break;
                    case BuiltinWorkspaceLiveMix:
                        glUniform2fv(slot.location, 1, source.workspace_view_mix.data());
                        break;
                    case BuiltinWorkspaceSameWallpaper:
                        glUniform1i(slot.location, source.workspace_same_wallpaper);
                        break;
                    case BuiltinPhysicalOrigin:
                        if (target.physical_placement)
                            glUniform2fv(
                                slot.location, 1, target.physical_placement->origin.data());
                        break;
                    case BuiltinPhysicalSource:
                        if (target.physical_placement)
                            glUniform4fv(
                                slot.location, 1, target.physical_placement->source.data());
                        break;
                    case BuiltinSnapshotBacking:
                        if (snapshot)
                            glUniform2iv(slot.location, 1, snapshot->backing_size.data());
                        else
                            glUniform2i(slot.location, 0, 0);
                        break;
                    case BuiltinSnapshotCropOrigin:
                        if (snapshot)
                            glUniform2iv(slot.location, 1, snapshot->crop_origin.data());
                        else
                            glUniform2i(slot.location, 0, 0);
                        break;
                    case BuiltinSnapshotRect:
                        if (snapshot)
                            glUniform4fv(slot.location, 1, snapshot->presentation.data());
                        else
                            glUniform4f(slot.location, 0, 0, 0, 0);
                        break;
                    case BuiltinSceneProjection:
                        if (scene)
                            glUniformMatrix4fv(
                                slot.location, 1, GL_FALSE, scene->projection.data());
                        break;
                    case BuiltinSceneInverse:
                        if (scene)
                            glUniformMatrix4fv(slot.location, 1, GL_FALSE, scene->inverse.data());
                        break;
                    case BuiltinSceneFrom:
                        if (scene) glUniform4fv(slot.location, 1, scene->from.data());
                        break;
                    case BuiltinSceneTo:
                        if (scene) glUniform4fv(slot.location, 1, scene->to.data());
                        break;
                    case BuiltinSceneCamera:
                        if (scene) glUniform4fv(slot.location, 1, scene->camera.data());
                        break;
                    case BuiltinSceneOrigin:
                        if (scene) glUniform4fv(slot.location, 1, scene->origin.data());
                        break;
                    case BuiltinSceneOptions:
                        if (scene) glUniform4fv(slot.location, 1, scene->options.data());
                        break;
                    default:
                        break;  // environment slots below
                }
                if (slot.builtin - 1 >= BuiltinOutputSize) {
                    // Environment slots mirror frame_uniforms' uses_environment gate.
                    switch (slot.builtin - 1) {
                        case BuiltinOutputSize:
                            if (m_uses_environment)
                                glUniform2fv(slot.location, 1, environment.output_size.data());
                            break;
                        case BuiltinOutputOrigin:
                            if (m_uses_environment)
                                glUniform2fv(slot.location, 1, environment.output_origin.data());
                            break;
                        case BuiltinOutputRect:
                            if (m_uses_environment)
                                glUniform4fv(slot.location, 1, environment.output_rect.data());
                            break;
                        case BuiltinOriginalUV:
                            if (m_uses_environment)
                                glUniform4fv(slot.location, 1, environment.original_uv.data());
                            break;
                        case BuiltinOriginalAvailable:
                            if (m_uses_environment)
                                glUniform1i(slot.location, environment.original != 0);
                            break;
                        case BuiltinProcessedAvailable:
                            if (m_uses_environment)
                                glUniform1i(slot.location, environment.processed != 0);
                            break;
                        case BuiltinStateAvailable:
                            if (m_uses_environment)
                                glUniform1i(slot.location, environment.state != 0);
                            break;
                        case BuiltinDisturbancesAvailable:
                            if (m_uses_environment)
                                glUniform1i(slot.location, environment.disturbances != 0);
                            break;
                        case BuiltinInteractionCount:
                            if (m_uses_environment)
                                glUniform1i(slot.location,
                                    static_cast<GLint>(environment.interactions.size()));
                            break;
                        default:
                            break;
                    }
                }
                continue;
            }
            const Value &value = values[slot.parameter - 1];
            if (slot.lowered_uint) {
                // C2 lowered one uint32 to a float pair (lo, hi) in Gles2UintLowering.
                const std::uint32_t uintValue = static_cast<std::uint32_t>(value.integer);
                glUniform2f(slot.location,
                    static_cast<GLfloat>(uintValue & 0xFFFFU),
                    static_cast<GLfloat>((uintValue >> 16) & 0xFFFFU));
            } else {
                set_plain_uniform(slot.location, value);
            }
        }

        std::array<GLint, gles_detail::MAX_SHADER_SAMPLERS> previous_textures{};
        // A borrowed texture can have multiple aliases. Restore each in reverse order.
        std::array<std::optional<gl::Gles2TextureSamplingScope>, gles_detail::MAX_SHADER_SAMPLERS>
            borrowed_sampling;
        std::size_t borrowed_count = 0;
        for (const auto &sampler : m_samplers_value2) {
            const GLuint texture = sampledTexture(sampler);
            glActiveTexture(GL_TEXTURE0 + sampler.unit);
            glGetIntegerv(sampler.native_volume ? GL_TEXTURE_BINDING_3D : GL_TEXTURE_BINDING_2D,
                &previous_textures[sampler.unit]);
            glBindTexture(sampler.native_volume ? GL_TEXTURE_3D : GL_TEXTURE_2D, texture);
            // FieldStorage allocation already bakes NEAREST/CLAMP_TO_EDGE into
            // the texture (FieldStorage.cpp:89-93); field slots keep that policy
            // and take no sampling-scope override. One predicate, shared by bind
            // and restore: SamplerSlot::borrows_sampling_scope.
            if (sampler.grid_fetch)
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            if (sampler.borrows_sampling_scope) {
                // Same sampling policy as the GLES3 borrowed-image sampler objects.
                borrowed_sampling[borrowed_count++].emplace(
                    GL_TEXTURE_2D, gl::Gles2SamplerState{GL_LINEAR, GL_LINEAR});
            }
        }

        if (blending != blend) {
            if (blend)
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
        }
        if (blend) {
            glBlendEquation(blend_equation);
            glBlendFunc(
                m_blend_source, target.composite ? GL_ONE_MINUS_SRC_ALPHA : m_blend_destination);
        }
        if (culling) glDisable(GL_CULL_FACE);
        if (target.submitted) *target.submitted = true;

        if (m_depth_test != DepthTest::Disabled) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(m_depth_test == DepthTest::Less ? GL_LESS : GL_LEQUAL);
            if (m_depth_clear) {
                glDepthMask(GL_TRUE);
                glClearDepthf(1.0F);
                glClear(GL_DEPTH_BUFFER_BIT);
            }
            glDepthMask(m_depth_write ? GL_TRUE : GL_FALSE);
        }
        if (m_vertex_array_path) {
            const gl::Gles2VertexArrayScope scope(m_capabilities, m_vertex_array_value2);
            glDrawArrays(m_primitive, 0, m_vertex_count_value2);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, m_buffer_value2);
            glEnableVertexAttribArray(vertex_id_location);
            glVertexAttribPointer(vertex_id_location, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
            glDrawArrays(m_primitive, 0, m_vertex_count_value2);
        }
        if (m_depth_test != DepthTest::Disabled) {
            glDepthFunc(static_cast<GLenum>(prior_depth_func));
            glDepthMask(prior_depth_mask);
            glClearDepthf(prior_depth_clear);
            if (!priorDepthTest) glDisable(GL_DEPTH_TEST);
        }

        // Unwind in reverse in case both uniforms borrow the same texture.
        for (auto sampler = m_samplers_value2.rbegin(); sampler != m_samplers_value2.rend();
            ++sampler) {
            glActiveTexture(GL_TEXTURE0 + sampler->unit);
            if (sampler->grid_fetch)
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            if (sampler->borrows_sampling_scope) borrowed_sampling[--borrowed_count].reset();
            glBindTexture(sampler->native_volume ? GL_TEXTURE_3D : GL_TEXTURE_2D,
                previous_textures[sampler->unit]);
        }
        if (!m_samplers_value2.empty()) glActiveTexture(previous_active_texture);
        if (culling) glEnable(GL_CULL_FACE);
        if (blending != blend) {
            if (blending)
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
        }
        if (blend) {
            glBlendEquationSeparate(blend_equation_rgb, blend_equation_alpha);
            glBlendFuncSeparate(
                blend_source, blend_destination, blend_source_alpha, blend_destination_alpha);
        }
        if (!m_vertex_array_path) {
            glBindBuffer(GL_ARRAY_BUFFER, prior_attrib_buffer);
            glVertexAttribPointer(vertex_id_location,
                prior_size,
                static_cast<GLenum>(prior_type),
                prior_normalized != 0,
                prior_stride,
                prior_pointer);
            if (prior_enabled == GL_FALSE) glDisableVertexAttribArray(vertex_id_location);
            glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
        }
        glUseProgram(previous_program);

        const GLenum error = glGetError();
        if (error != GL_NO_ERROR)
            return std::unexpected("draw raised GL error " + std::to_string(error));
        return {};
    }
}  // namespace hyprimate::shader
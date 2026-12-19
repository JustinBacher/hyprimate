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
#include "shader/GlesRuntimePrivate.hpp"
#include "shader/GlesState.hpp"

namespace hyprimate::shader {
    namespace {
        // The generated default-quad contract: C2 lowers gl_VertexID to this
        // attribute (Gles2Compiler.hpp). The direct path draws exactly the
        // four-vertex strip the generated vertex stage expects.
        constexpr std::string_view kVertexIdAttribute = "a_vertex_id";

        // The generated default quad: p = ((id << 1) & 2, id & 2) for ids
        // 0..3 as one GL_TRIANGLE_STRIP (Package.hpp default_vertex).
        constexpr std::array<float, 4> kQuadVertexIds = {0.0F, 1.0F, 2.0F, 3.0F};
        constexpr GLsizei kQuadVertexCount = 4;

        // The borrowed-texture contract: Source carries exactly these two.
        constexpr std::string_view kSourceSampler = "hypr_source";
        constexpr std::string_view kDestinationSampler = "hypr_destination";

        struct BuiltinSpec {
            std::string_view name;
            std::int32_t scalar_type;
            std::uint32_t components;
            std::uint32_t columns;
            std::size_t slot;
        };
        // Mirrors BUILTINS (GlesProgram.cpp) types for the served slots.
        const std::vector<BuiltinSpec> kServed = {
            {"hypr_progress", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinProgress},
            {"hypr_elapsed", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinElapsed},
            {"hypr_delta", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinDelta},
            {"hypr_duration", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinDuration},
            {"hypr_scale", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinScale},
            {"hypr_size", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinSizeXY},
            {"hypr_target_size", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinTargetSize},
            {"hypr_pointer", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinPointer},
            {"hypr_source_uv", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSourceUV},
            {"hypr_domain", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinDomain},
            {"hypr_event", HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, BuiltinEventID},
            {"hypr_pointer_valid", HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BuiltinPointerValid},
            {"hypr_fullscreen", HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BuiltinFullscreen},
            {"hypr_destination_uv", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinDestinationUV},
            {"hypr_geometry", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinGeometry},
            {"hypr_previous_geometry", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinPreviousGeometry},
            {"hypr_velocity", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinVelocity},
            {"hypr_direction", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinDirection},
            {"hypr_held", HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BuiltinHeld},
            {"hypr_settling", HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BuiltinSettling},
            {"hypr_blur_mask", HYPRIMATE_GLES2_SCALAR_BOOLEAN, 1, 1, BuiltinBlurMask},
            {"hypr_output_size", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinOutputSize},
            {"hypr_output_origin", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinOutputOrigin},
            {"hypr_output_rect", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinOutputRect},
            {"hypr_wallpaper_uv", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinOriginalUV},
            {"hypr_wallpaper_original_available",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinOriginalAvailable},
            {"hypr_wallpaper_processed_available",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinProcessedAvailable},
            {"hypr_environment_state_available",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinStateAvailable},
            {"hypr_disturbances_available",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinDisturbancesAvailable},
            {"hypr_interaction_count",
                HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                1,
                1,
                BuiltinInteractionCount},
            {"hypr_workspace_live_mix",
                HYPRIMATE_GLES2_SCALAR_FLOAT,
                2,
                1,
                BuiltinWorkspaceLiveMix},
            {"hypr_workspace_same_wallpaper",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinWorkspaceSameWallpaper},
            {"hypr_snapshot_backing",
                HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                2,
                1,
                BuiltinSnapshotBacking},
            {"hypr_snapshot_crop_origin",
                HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER,
                2,
                1,
                BuiltinSnapshotCropOrigin},
            {"hypr_snapshot_rect", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSnapshotRect},
            {"hypr_window_body", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinWindowBody},
            {"hypr_window_goal_body", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinWindowGoalBody},
            {"hypr_window_cursor", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinWindowCursor},
            {"hypr_window_cursor_valid",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinWindowCursorValid},
            {"hypr_drag_velocity", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinDragVelocity},
            {"hypr_drag_velocity_valid",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinDragVelocityValid},
            {"hypr_lower_scene_available",
                HYPRIMATE_GLES2_SCALAR_BOOLEAN,
                1,
                1,
                BuiltinLowerSceneAvailable},
            {"hypr_lower_scene_uv", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinLowerSceneUV},
            {"hypr_window_rounding", HYPRIMATE_GLES2_SCALAR_FLOAT, 1, 1, BuiltinWindowRounding},
            {"hypr_window_radii", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinWindowRadii},
            {"hypr_window_rounding_power",
                HYPRIMATE_GLES2_SCALAR_FLOAT,
                1,
                1,
                BuiltinWindowRoundingPower},
            {"hypr_scene_projection", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 4, BuiltinSceneProjection},
            {"hypr_scene_inverse", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 4, BuiltinSceneInverse},
            {"hypr_scene_from", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSceneFrom},
            {"hypr_scene_to", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSceneTo},
            {"hypr_scene_camera", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSceneCamera},
            {"hypr_scene_origin", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSceneOrigin},
            {"hypr_scene_options", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSceneOptions},
            {"hypr_seed", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinSeed},
            {"hypr_iteration", HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, BuiltinIteration},
            {"hypr_iterations", HYPRIMATE_GLES2_SCALAR_SIGNED_INTEGER, 1, 1, BuiltinIterations},
            {"hypr_physical_origin", HYPRIMATE_GLES2_SCALAR_FLOAT, 2, 1, BuiltinPhysicalOrigin},
            {"hypr_physical_source", HYPRIMATE_GLES2_SCALAR_FLOAT, 4, 1, BuiltinPhysicalSource},
        };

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
                std::string log = info_log(shader,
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

        [[nodiscard]] const BuiltinSpec *find_builtin(std::string_view name) noexcept {
            const auto found = std::find_if(kServed.begin(),
                kServed.end(),
                [&](const BuiltinSpec &spec) { return spec.name == name; });
            return found == kServed.end() ? nullptr : &*found;
        }

        // The ES3 gates of GlesProgram.cpp:443-467, kept identical so a pass
        // admitted by one path meets the same rules here.
        [[nodiscard]] std::expected<void, std::string> gate_builtin(std::size_t slot,
            const Package &package,
            const Pass &pass,
            const std::string &prefix,
            std::string_view uniform) {
            if (builtin_unservable(slot))
                return std::unexpected(
                    prefix + std::string{uniform} + " has no direct-raster value source");
            if (slot >= BuiltinSnapshotBacking && slot <= BuiltinDragVelocityValid &&
                !package.window_lifecycle)
                return std::unexpected(
                    prefix + std::string{uniform} + " requires window lifecycle");
            if ((slot == BuiltinLowerSceneAvailable || slot == BuiltinLowerSceneUV) &&
                (!package.window_lifecycle || pass.phase != Phase::Render ||
                    pass.transform_feedback || pass.outputs.empty() ||
                    pass.outputs.front().kind != ResourceKind::Output))
                return std::unexpected(
                    prefix + std::string{uniform} + " requires a window color raster pass");
            if (slot >= BuiltinSceneProjection && slot <= BuiltinSceneOptions &&
                package.workspace_capture.scene != WorkspaceScene::ItemCards)
                return std::unexpected(
                    prefix + std::string{uniform} + " requires a workspace scene raster pass");
            if ((slot == BuiltinWorkspaceLiveMix || slot == BuiltinWorkspaceSameWallpaper) &&
                package.workspace_capture.profile != WorkspaceCaptureProfile::SceneStack)
                return std::unexpected(
                    prefix + std::string{uniform} + " requires a scene_stack raster render pass");
            return {};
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
        : capabilities_(other.capabilities_),
          vertex_array_path_(other.vertex_array_path_),
          program_(other.program_),
          buffer_(other.buffer_),
          vertex_array_(other.vertex_array_),
          vertex_id_location_(other.vertex_id_location_),
          blend_enabled_(other.blend_enabled_),
          blend_equation_(other.blend_equation_),
          blend_source_(other.blend_source_),
          blend_destination_(other.blend_destination_),
          primitive_(other.primitive_),
          vertex_count_(other.vertex_count_),
          depth_test_(other.depth_test_),
          depth_clear_(other.depth_clear_),
          depth_write_(other.depth_write_),
          uses_environment_(other.uses_environment_),
          parameter_count_(other.parameter_count_),
          uniforms_(std::move(other.uniforms_)),
          samplers_(std::move(other.samplers_)),
          field_views_(std::move(other.field_views_)) {
        // The source must not release the stolen handles on destruction.
        other.program_ = 0;
        other.buffer_ = 0;
        other.vertex_array_ = 0;
    }

    Gles2RasterPass &Gles2RasterPass::operator=(Gles2RasterPass &&other) noexcept {
        if (this == &other) return *this;
        if (program_ != 0) glDeleteProgram(program_);
        if (buffer_ != 0) {
            GLuint buffer = buffer_;
            glDeleteBuffers(1, &buffer);
        }
        gl::gles2_delete_vertex_array(capabilities_, vertex_array_);
        capabilities_ = other.capabilities_;
        vertex_array_path_ = other.vertex_array_path_;
        program_ = other.program_;
        buffer_ = other.buffer_;
        vertex_array_ = other.vertex_array_;
        vertex_id_location_ = other.vertex_id_location_;
        blend_enabled_ = other.blend_enabled_;
        blend_equation_ = other.blend_equation_;
        blend_source_ = other.blend_source_;
        blend_destination_ = other.blend_destination_;
        primitive_ = other.primitive_;
        vertex_count_ = other.vertex_count_;
        depth_test_ = other.depth_test_;
        depth_clear_ = other.depth_clear_;
        depth_write_ = other.depth_write_;
        uses_environment_ = other.uses_environment_;
        parameter_count_ = other.parameter_count_;
        uniforms_ = std::move(other.uniforms_);
        samplers_ = std::move(other.samplers_);
        field_views_ = std::move(other.field_views_);
        other.program_ = 0;
        other.buffer_ = 0;
        other.vertex_array_ = 0;
        return *this;
    }

    Gles2RasterPass::~Gles2RasterPass() {
        if (program_ != 0) glDeleteProgram(program_);
        if (buffer_ != 0) {
            GLuint buffer = buffer_;
            glDeleteBuffers(1, &buffer);
        }
        gl::gles2_delete_vertex_array(capabilities_, vertex_array_);
    }

    void Gles2RasterPass::abandon() noexcept {
        program_ = 0;
        buffer_ = 0;
        vertex_array_ = 0;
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
        GLsizei vertex_count = kQuadVertexCount;
        std::vector<float> vertex_ids(kQuadVertexIds.begin(), kQuadVertexIds.end());
        if (pass.mesh >= 0) {
            const std::size_t mesh_index = static_cast<std::size_t>(pass.mesh);
            if (mesh_index >= package.meshes.size())
                return std::unexpected(prefix + "pass references a mesh outside the package");
            const Mesh &mesh = package.meshes[mesh_index];
            if (!mesh.attributes.empty())
                return std::unexpected(prefix + "mesh has vertex attributes");
            if (!mesh.indices.empty() || mesh.index_stream)
                return std::unexpected(
                    prefix + "indexed meshes are outside the GLES 2.0 direct raster path");
            if (mesh.instances != 1)
                return std::unexpected(
                    prefix + "instanced meshes are outside the GLES 2.0 direct raster path");
            if (mesh.drawCountParameter >= 0 || mesh.drawInstancesParameter >= 0)
                return std::unexpected(
                    prefix + "draw-count meshes are outside the GLES 2.0 direct raster path");
            if (mesh.count == 0) return std::unexpected(prefix + "mesh declares no vertices");
            const std::uint32_t per_primitive = mesh.primitive == Primitive::Triangles ? 3U
                                                : mesh.primitive == Primitive::Lines   ? 2U
                                                                                       : 1U;
            if (mesh.count % per_primitive != 0)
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
        DepthTest depth_test = pass.depth_test;
        bool depth_clear = false, depth_write = true;
        if (depth_test != DepthTest::Disabled) {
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
        if (attribute_bindings.size() != 1 || attribute_bindings[0]->name != kVertexIdAttribute) {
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
        const auto sampler_source = [&](std::string_view name) -> std::optional<Ref> {
            if (name == kSourceSampler) return Ref{ResourceKind::Source};
            if (name == kDestinationSampler) return Ref{ResourceKind::Destination};
            const auto input = std::ranges::find(pass.inputs, name, &Binding::name);
            if (input == pass.inputs.end() || input->resource.kind != ResourceKind::Texture)
                return std::nullopt;
            return input->resource;
        };
        const auto volume_texture = [&](Ref ref) -> GLuint {
            if (ref.kind != ResourceKind::Texture || ref.index >= volume_textures.size()) return 0;
            return volume_textures[ref.index];
        };
        // Typed sampled-field views: one record per admitted packed uint field
        // sampler, matched to the reflected sampler by NAME (hc_tex_<alias>).
        // Validated in full before any active sampler is admitted.
        const auto find_field_view = [&](std::string_view name) -> const SampledFieldView * {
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
            const bool is_field = find_field_view(binding->name) != nullptr;
            if (is_field) {
                // A view admits only a field-kind sampler: never a borrowed or
                // package-input one.
                if (sampler_source(binding->name))
                    return std::unexpected(prefix + "sampled field view " + binding->name +
                                           " matches a non-field sampler");
                continue;
            }
            if (!sampler_source(binding->name))
                return std::unexpected(prefix + "unsupported GLES 2.0 sampler: " + binding->name);
        }
        const auto find_sampler_binding =
            [&](std::string_view name) -> const Gles2SidecarBinding * {
            const auto found = std::find_if(sampler_bindings.begin(),
                sampler_bindings.end(),
                [&](const Gles2SidecarBinding *binding) { return binding->name == name; });
            return found == sampler_bindings.end() ? nullptr : *found;
        };

        // Classify every uniform before touching GL: builtin table, package
        // parameter, derived texture size, lowered uint32.
        Gles2RasterPass prepared;
        prepared.capabilities_ = capabilities;
        prepared.parameter_count_ = package.parameters.size();
        prepared.field_views_.assign(field_views.begin(), field_views.end());
        prepared.uses_environment_ = package.environment.used();
        const auto *raw_extensions = glGetString(GL_EXTENSIONS);
        const bool minmax = gl::has_extension(
            raw_extensions ? std::string_view(reinterpret_cast<const char *>(raw_extensions))
                           : std::string_view{},
            "GL_EXT_blend_minmax");
        const auto blend = blend_setup(pass.blend, minmax);
        if (!blend)
            return std::unexpected(
                prefix + "blend mode is outside the GLES 2.0 direct raster path");
        prepared.blend_enabled_ = blend->enabled;
        prepared.blend_equation_ = blend->equation;
        prepared.blend_source_ = blend->source;
        prepared.blend_destination_ = blend->destination;
        prepared.primitive_ = primitive;
        prepared.vertex_count_ = vertex_count;
        prepared.depth_test_ = depth_test;
        prepared.depth_clear_ = depth_clear;
        prepared.depth_write_ = depth_write;

        for (const auto *binding : uniform_bindings) {
            const std::string_view name = binding->name;
            if (binding->array_size > 1)
                return std::unexpected(
                    prefix + "uniform arrays are not direct raster uniforms: " + std::string{name});
            const int32_t role = binding->role;
            if (role == HYPRIMATE_GLES2_ROLE_TEXTURE_SIZE) {
                const Gles2SidecarBinding *source = find_sampler_binding(binding->source.c_str());
                if (source == nullptr)
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " names no reflected sampler");
                if (binding->scalar_type != HYPRIMATE_GLES2_SCALAR_FLOAT ||
                    binding->components != 2)
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " has reflected type " + reflected_type(*binding) +
                                           ", expected float x 2");
                if (const auto *view = find_field_view(source->name)) {
                    UniformSlot slot;
                    slot.name = std::string{name};
                    slot.field_texsize = view->logical;
                    prepared.uniforms_.push_back(std::move(slot));
                    continue;
                }
                const Ref sampled = *sampler_source(source->name);
                if (sampled.kind == ResourceKind::Destination || volume_texture(sampled))
                    return std::unexpected(prefix + "texture-size uniform " + std::string{name} +
                                           " needs a 2D input with a known extent");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.tex_source = sampled;
                prepared.uniforms_.push_back(std::move(slot));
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
                prepared.uniforms_.push_back(std::move(slot));
                continue;
            }
            // Packed field logical-size uniform: hc_size_<alias> carries the
            // field's logical extent, matched by NAME to the declared field
            // input — the same contract the GLES 3.0 path serves via
            // field_size(). The sidecar reflects it as a plain declared
            // uniform, so the role-based TEXTURE_SIZE branch never sees it.
            {
                const auto field_target =
                    std::ranges::find_if(pass.inputs, [&](const Binding &input) {
                        return input.resource.kind == ResourceKind::Field &&
                               name == packed_field_size_name(input.name);
                    });
                if (field_target != pass.inputs.end()) {
                    const auto *view =
                        find_field_view(packed_field_sampler_name(field_target->name));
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
                    prepared.uniforms_.push_back(std::move(slot));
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
            if (const BuiltinSpec *spec = find_builtin(name)) {
                if (binding->scalar_type != spec->scalar_type ||
                    binding->components != spec->components || binding->columns != spec->columns)
                    return std::unexpected(
                        prefix + std::string{name} + " does not match the builtin uniform type");
                UniformSlot slot;
                slot.name = std::string{name};
                slot.builtin = spec->slot + 1;
                prepared.uniforms_.push_back(std::move(slot));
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
                prepared.uniforms_.push_back(std::move(slot));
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
        auto cleanup = [&prepared] {
            if (prepared.program_ != 0) {
                glDeleteProgram(prepared.program_);
                prepared.program_ = 0;
            }
            if (prepared.buffer_ != 0) {
                GLuint buffer = prepared.buffer_;
                glDeleteBuffers(1, &buffer);
                prepared.buffer_ = 0;
            }
            gl::gles2_delete_vertex_array(prepared.capabilities_, prepared.vertex_array_);
            prepared.vertex_array_ = 0;
        };

        if (auto shader = compile_shader(GL_VERTEX_SHADER, vertex.source, prefix); !shader) {
            return std::unexpected(shader.error());
        } else {
            shaders[0] = *shader;
        }
        if (auto shader = compile_shader(GL_FRAGMENT_SHADER, fragment.source, prefix); !shader) {
            glDeleteShader(shaders[0]);
            return std::unexpected(shader.error());
        } else {
            shaders[1] = *shader;
        }

        prepared.program_ = glCreateProgram();
        if (prepared.program_ == 0) {
            glDeleteShader(shaders[0]);
            glDeleteShader(shaders[1]);
            return std::unexpected(prefix + "program object creation failed");
        }
        glAttachShader(prepared.program_, shaders[0]);
        glAttachShader(prepared.program_, shaders[1]);
        glBindAttribLocation(prepared.program_, vertex_id.location, vertex_id.name.c_str());
        glLinkProgram(prepared.program_);
        glDeleteShader(shaders[0]);
        glDeleteShader(shaders[1]);
        GLint link_status = GL_FALSE;
        glGetProgramiv(prepared.program_, GL_LINK_STATUS, &link_status);
        if (link_status == GL_FALSE) {
            std::string log = info_log(prepared.program_,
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
        const GLint actual_vertex_id =
            glGetAttribLocation(prepared.program_, vertex_id.name.c_str());
        if (actual_vertex_id < 0 || actual_vertex_id != static_cast<GLint>(vertex_id.location)) {
            cleanup();
            return std::unexpected(
                prefix + "vertex-id attribute location did not bind to reflected slot");
        }
        prepared.vertex_id_location_ = actual_vertex_id;
        for (auto &slot : prepared.uniforms_) {
            slot.location = glGetUniformLocation(prepared.program_, slot.name.c_str());
            if (slot.location < 0) continue;
            if (slot.builtin != 0) {
                if (const auto gate =
                        gate_builtin(slot.builtin - 1, package, pass, prefix, slot.name);
                    !gate) {
                    cleanup();
                    return std::unexpected(gate.error());
                }
            }
        }
        for (const auto *binding : sampler_bindings) {
            if (std::ranges::find(prepared.samplers_, binding->name, &SamplerSlot::name) !=
                prepared.samplers_.end())
                continue;
            const GLint location = glGetUniformLocation(prepared.program_, binding->name.c_str());
            if (location < 0) continue;  // linker-stripped: no unit is assigned
            if (prepared.samplers_.size() == gles_detail::MAX_SHADER_SAMPLERS) {
                cleanup();
                return std::unexpected(prefix + "too many active GLES 2.0 samplers");
            }
            SamplerSlot slot;
            slot.name = binding->name;
            slot.location = location;
            slot.unit = static_cast<GLuint>(prepared.samplers_.size());
            if (find_field_view(binding->name)) {
                slot.field_view = static_cast<std::size_t>(
                    std::ranges::find(
                        prepared.field_views_, binding->name, &SampledFieldView::name) -
                    prepared.field_views_.begin());
            } else {
                slot.source = *sampler_source(binding->name);
                slot.volume = volume_texture(slot.source);
                slot.borrows_sampling_scope = slot.source.kind != ResourceKind::Texture;
            }
            prepared.samplers_.push_back(std::move(slot));
        }
        GLint previous_program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        GLint previous_buffer = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_buffer);

        glUseProgram(prepared.program_);
        for (const auto &sampler : prepared.samplers_) {
            glUniform1i(sampler.location, static_cast<GLint>(sampler.unit));
        }

        glGenBuffers(1, &prepared.buffer_);
        if (prepared.buffer_ == 0) {
            glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
            glUseProgram(previous_program);
            cleanup();
            return std::unexpected(prefix + "vertex buffer generation failed");
        }
        glBindBuffer(GL_ARRAY_BUFFER, prepared.buffer_);
        glBufferData(GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(vertex_ids.size() * sizeof(float)),
            vertex_ids.data(),
            GL_STATIC_DRAW);

        prepared.vertex_array_path_ = gl::select_gles2_vertex_path(capabilities) ==
                                      gl::Gles2VertexSourcePath::VertexArrayObject;
        if (prepared.vertex_array_path_) {
            prepared.vertex_array_ = gl::gles2_generate_vertex_array(capabilities);
            if (prepared.vertex_array_ == 0) {
                glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
                glUseProgram(previous_program);
                cleanup();
                return std::unexpected(prefix + "vertex array generation failed");
            }
            gl::Gles2VertexArrayScope scope(capabilities, prepared.vertex_array_);
            glEnableVertexAttribArray(prepared.vertex_id_location_);
            glVertexAttribPointer(prepared.vertex_id_location_, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
        }

        glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
        glUseProgram(previous_program);
        return prepared;
    }

    bool Gles2RasterPass::uses_destination() const noexcept {
        return std::ranges::any_of(samplers_,
            [](const auto &sampler) { return sampler.source.kind == ResourceKind::Destination; });
    }

    std::expected<void, std::string> Gles2RasterPass::draw(const Frame &frame,
        const Source &source,
        const Target &target,
        const Values &values,
        const Gles2RasterTargets *resources,
        const Gles2DrawContext &context) const {
        const auto sampled_texture = [&](const SamplerSlot &slot) -> GLuint {
            if (slot.field_view) return field_views_[*slot.field_view].texture;
            if (slot.volume) return slot.volume;
            if (slot.source.kind == ResourceKind::Source) return source.texture;
            if (slot.source.kind == ResourceKind::Destination) return source.destination_texture;
            return resources ? resources->texture(slot.source) : 0;
        };
        const auto sampled_extent = [&](Ref ref) {
            return ref.kind == ResourceKind::Source
                       ? gles_detail::Extent{source.width, source.height}
                       : (resources ? resources->texture_extent(ref.index) : gles_detail::Extent{});
        };
        // Every check below runs before the first GL call of the draw.
        if (values.size() != parameter_count_)
            return std::unexpected(
                "resolved values must match the package parameters "
                "positionally: got " +
                std::to_string(values.size()) + ", expected " + std::to_string(parameter_count_));
        if (!target.clips.empty())
            return std::unexpected("clip submissions are outside the direct raster path");
        if (target.private_clip || target.final_viewport || target.physical_placement)
            return std::unexpected(
                "clipped or physically placed targets are outside the direct raster path");
        for (const auto &slot : uniforms_) {
            if (slot.location < 0 || slot.parameter == 0) continue;
            const Value &value = values[slot.parameter - 1];
            const bool matches = slot.lowered_uint ? value.type == ValueType::Int
                                                   : value.type == slot.parameter_type;
            if (!matches)
                return std::unexpected(
                    "uniform " + slot.name + ": value type does not match the package parameter");
        }
        for (const auto &sampler : samplers_) {
            const GLuint texture = sampled_texture(sampler);
            if (!texture || texture == target.texture)
                return std::unexpected("missing or aliased GLES 2.0 sampler " + sampler.name);
        }
        for (const auto &slot : uniforms_) {
            if (slot.location < 0) continue;
            if (!slot.tex_source) continue;
            const auto extent = sampled_extent(*slot.tex_source);
            if (!extent.width || !extent.height)
                return std::unexpected(slot.name + " needs a positive sampled extent");
        }

        // Save exactly the state the draw touches.
        GLint previous_program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        GLint previous_active_texture = 0;
        if (!samplers_.empty()) glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
        GLint previous_buffer = 0;
        const bool culling = glIsEnabled(GL_CULL_FACE) == GL_TRUE;
        const bool blending = glIsEnabled(GL_BLEND) == GL_TRUE;
        const bool blend = blend_enabled_ || target.composite;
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
        GLboolean prior_depth_test = glIsEnabled(GL_DEPTH_TEST) == GL_TRUE ? GL_TRUE : GL_FALSE;
        GLint prior_depth_func = 0;
        GLboolean prior_depth_mask = GL_TRUE;
        GLfloat prior_depth_clear = 0;
        if (depth_test_ != DepthTest::Disabled) {
            glGetIntegerv(GL_DEPTH_FUNC, &prior_depth_func);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &prior_depth_mask);
            glGetFloatv(GL_DEPTH_CLEAR_VALUE, &prior_depth_clear);
        }
        // A disabled array still has its own pointer descriptor and buffer binding.
        GLint prior_enabled = 0, prior_attrib_buffer = 0;
        GLint prior_size = 0, prior_stride = 0, prior_type = 0, prior_normalized = 0;
        void *prior_pointer = nullptr;
        if (!vertex_array_path_) {
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_buffer);
            glGetVertexAttribiv(
                vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prior_enabled);
            glGetVertexAttribiv(
                vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &prior_attrib_buffer);
            glGetVertexAttribiv(vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_SIZE, &prior_size);
            glGetVertexAttribiv(vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_TYPE, &prior_type);
            glGetVertexAttribiv(vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &prior_stride);
            glGetVertexAttribiv(
                vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &prior_normalized);
            glGetVertexAttribPointerv(
                vertex_id_location_, GL_VERTEX_ATTRIB_ARRAY_POINTER, &prior_pointer);
        }

        glUseProgram(program_);
        const WorkspaceSceneInputs *scene = source.workspace_scene;
        const std::optional<IsolatedSnapshotSampling> &snapshot = source.snapshot_sampling;
        const EnvironmentInputs &environment = source.environment;
        for (const auto &slot : uniforms_) {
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
                const auto extent = sampled_extent(*slot.tex_source);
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
                            target.window_rounding.topLeft,
                            target.window_rounding.topRight,
                            target.window_rounding.bottomRight,
                            target.window_rounding.bottomLeft);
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
                            if (uses_environment_)
                                glUniform2fv(slot.location, 1, environment.output_size.data());
                            break;
                        case BuiltinOutputOrigin:
                            if (uses_environment_)
                                glUniform2fv(slot.location, 1, environment.output_origin.data());
                            break;
                        case BuiltinOutputRect:
                            if (uses_environment_)
                                glUniform4fv(slot.location, 1, environment.output_rect.data());
                            break;
                        case BuiltinOriginalUV:
                            if (uses_environment_)
                                glUniform4fv(slot.location, 1, environment.original_uv.data());
                            break;
                        case BuiltinOriginalAvailable:
                            if (uses_environment_)
                                glUniform1i(slot.location, environment.original != 0);
                            break;
                        case BuiltinProcessedAvailable:
                            if (uses_environment_)
                                glUniform1i(slot.location, environment.processed != 0);
                            break;
                        case BuiltinStateAvailable:
                            if (uses_environment_)
                                glUniform1i(slot.location, environment.state != 0);
                            break;
                        case BuiltinDisturbancesAvailable:
                            if (uses_environment_)
                                glUniform1i(slot.location, environment.disturbances != 0);
                            break;
                        case BuiltinInteractionCount:
                            if (uses_environment_)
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
                const std::uint32_t uint_value = static_cast<std::uint32_t>(value.integer);
                glUniform2f(slot.location,
                    static_cast<GLfloat>(uint_value & 0xFFFFU),
                    static_cast<GLfloat>((uint_value >> 16) & 0xFFFFU));
            } else {
                set_plain_uniform(slot.location, value);
            }
        }

        std::array<GLint, gles_detail::MAX_SHADER_SAMPLERS> previous_textures{};
        // Only the two borrowed images need texture-state overrides; the
        // owned atlases already have the sampling policy baked into their layout.
        std::array<std::optional<gl::Gles2TextureSamplingScope>, 2> borrowed_sampling;
        std::size_t borrowed_count = 0;
        for (const auto &sampler : samplers_) {
            const GLuint texture = sampled_texture(sampler);
            glActiveTexture(GL_TEXTURE0 + sampler.unit);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_textures[sampler.unit]);
            glBindTexture(GL_TEXTURE_2D, texture);
            // FieldStorage allocation already bakes NEAREST/CLAMP_TO_EDGE into
            // the texture (FieldStorage.cpp:89-93); field slots keep that policy
            // and take no sampling-scope override. One predicate, shared by bind
            // and restore: SamplerSlot::borrows_sampling_scope.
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
            glBlendEquation(blend_equation_);
            glBlendFunc(
                blend_source_, target.composite ? GL_ONE_MINUS_SRC_ALPHA : blend_destination_);
        }
        if (culling) glDisable(GL_CULL_FACE);
        if (target.submitted) *target.submitted = true;

        if (depth_test_ != DepthTest::Disabled) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(depth_test_ == DepthTest::Less ? GL_LESS : GL_LEQUAL);
            if (depth_clear_) {
                glDepthMask(GL_TRUE);
                glClearDepthf(1.0F);
                glClear(GL_DEPTH_BUFFER_BIT);
            }
            glDepthMask(depth_write_ ? GL_TRUE : GL_FALSE);
        }
        if (vertex_array_path_) {
            gl::Gles2VertexArrayScope scope(capabilities_, vertex_array_);
            glDrawArrays(primitive_, 0, vertex_count_);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, buffer_);
            glEnableVertexAttribArray(vertex_id_location_);
            glVertexAttribPointer(vertex_id_location_, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
            glDrawArrays(primitive_, 0, vertex_count_);
        }
        if (depth_test_ != DepthTest::Disabled) {
            glDepthFunc(static_cast<GLenum>(prior_depth_func));
            glDepthMask(prior_depth_mask);
            glClearDepthf(prior_depth_clear);
            if (!prior_depth_test) glDisable(GL_DEPTH_TEST);
        }

        // Unwind in reverse in case both uniforms borrow the same texture.
        for (auto sampler = samplers_.rbegin(); sampler != samplers_.rend(); ++sampler) {
            glActiveTexture(GL_TEXTURE0 + sampler->unit);
            if (sampler->borrows_sampling_scope) borrowed_sampling[--borrowed_count].reset();
            glBindTexture(GL_TEXTURE_2D, previous_textures[sampler->unit]);
        }
        if (!samplers_.empty()) glActiveTexture(previous_active_texture);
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
        if (!vertex_array_path_) {
            glBindBuffer(GL_ARRAY_BUFFER, prior_attrib_buffer);
            glVertexAttribPointer(vertex_id_location_,
                prior_size,
                static_cast<GLenum>(prior_type),
                prior_normalized != 0,
                prior_stride,
                prior_pointer);
            if (prior_enabled == GL_FALSE) glDisableVertexAttribArray(vertex_id_location_);
            glBindBuffer(GL_ARRAY_BUFFER, previous_buffer);
        }
        glUseProgram(previous_program);

        const GLenum error = glGetError();
        if (error != GL_NO_ERROR)
            return std::unexpected("draw raised GL error " + std::to_string(error));
        return {};
    }
}  // namespace hyprimate::shader
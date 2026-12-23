#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <deque>
#include <expected>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Gles2RasterExecution.hpp"
#include "GlesBuiltinTable.hpp"
#include "GlesRuntimePrivate.hpp"
#include "PackageValidationPrivate.hpp"
#include "PackageWasm.hpp"
#include "gl/Gles2Capabilities.hpp"
#include "gl/Gles2TextureAtlas.hpp"
#include "gl/GlslTokens.hpp"
#include "gl/ShaderCompile.hpp"

namespace hyprimate::shader {
    using namespace gles_detail;

    namespace {
        constexpr std::array<GLenum, 6> VALUE_TYPES{
            GL_FLOAT, GL_INT, GL_BOOL, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4};
        unsigned float_columns(GLenum type) {
            switch (type) {
                case GL_FLOAT:
                case GL_FLOAT_VEC2:
                case GL_FLOAT_VEC3:
                case GL_FLOAT_VEC4:
                    return 1;
                case GL_FLOAT_MAT2:
                case GL_FLOAT_MAT2x3:
                case GL_FLOAT_MAT2x4:
                    return 2;
                case GL_FLOAT_MAT3:
                case GL_FLOAT_MAT3x2:
                case GL_FLOAT_MAT3x4:
                    return 3;
                case GL_FLOAT_MAT4:
                case GL_FLOAT_MAT4x2:
                case GL_FLOAT_MAT4x3:
                    return 4;
                default:
                    return 0;
            }
        }

        unsigned float_components(GLenum type) {
            switch (type) {
                case GL_FLOAT:
                    return 1;
                case GL_FLOAT_VEC2:
                    return 2;
                case GL_FLOAT_VEC3:
                    return 3;
                case GL_FLOAT_VEC4:
                case GL_FLOAT_MAT2:
                    return 4;
                case GL_FLOAT_MAT2x3:
                case GL_FLOAT_MAT3x2:
                    return 6;
                case GL_FLOAT_MAT2x4:
                case GL_FLOAT_MAT4x2:
                    return 8;
                case GL_FLOAT_MAT3:
                    return 9;
                case GL_FLOAT_MAT3x4:
                case GL_FLOAT_MAT4x3:
                    return 12;
                case GL_FLOAT_MAT4:
                    return 16;
                default:
                    return 0;
            }
        }

        GLenum field_sampler_type(compute::Type type) {
            switch (type.scalar) {
                case compute::Element::Float:
                    return GL_UNSIGNED_INT_SAMPLER_2D;
                case compute::Element::Int:
                    return GL_INT_SAMPLER_2D;
                case compute::Element::Uint:
                    return GL_UNSIGNED_INT_SAMPLER_2D;
            }
            return 0;
        }

        std::optional<std::pair<Ref, compute::Type>> field_sampler(
            const Package &package, const Pass &pass, std::string_view name) {
            for (const auto &input : pass.inputs) {
                if (input.resource.kind != ResourceKind::Field) continue;
                if (name == packed_field_sampler_name(input.name)) {
                    return std::pair{input.resource, package.fields[input.resource.index].type};
                }
            }
            return std::nullopt;
        }

        std::optional<std::pair<Ref, compute::Type>> field_size(
            const Package &package, const Pass &pass, std::string_view name) {
            for (const auto &input : pass.inputs) {
                if (input.resource.kind != ResourceKind::Field) continue;
                if (name == packed_field_size_name(input.name)) {
                    return std::pair{input.resource, package.fields[input.resource.index].type};
                }
            }
            return std::nullopt;
        }

        // Deduplicates identical stage compilations within one prepare()
        // (screen-layer placements duplicate pass sources verbatim). The
        // cache owns every compiled shader until prepare() returns; link()
        // detaches before any outcome, so deleting cache-owned shaders can
        // never invalidate a linked program.
        struct ShaderCache {
            struct Entry {
                GLenum type;
                std::string source;
                GLuint shader;
            };
            std::vector<Entry> entries;

            ~ShaderCache() {
                for (const auto &entry : entries) {
                    glDeleteShader(entry.shader);
                }
            }
            GLuint get(GLenum type, const std::string &source, std::string &error) {
                for (const auto &entry : entries) {
                    if (entry.type == type && entry.source == source) {
                        return entry.shader;
                    }
                }
                entries.emplace_back(Entry{type, source, 0});
                auto &entry = entries.back();
                const auto shader = gl::compile_shader(type, source, error);
                if (shader == 0) {
                    entries.pop_back();
                    return 0;
                }
                entry.shader = shader;
                return shader;
            }
        };

        struct LinkedProgram {
            std::string vertex, fragment;
            Phase phase;
            bool transform_feedback;
            std::vector<std::string> varyings;
            std::vector<Binding> inputs, blocks;
            std::vector<unsigned> cpu_parameters;
            std::vector<Ref> outputs;
            GLuint program;
        };

        bool shareable_program(const Package &, const Pass &pass) {
            // Ordinary raster draws overwrite built-ins and CPU-driven parameters on every
            // pass. Keep UBOs and transform feedback unshared because their binding
            // contracts are program-object state; reflection, VAOs and per-pass sampler
            // and block bindings stay private to each CompiledPass.
            return pass.phase == Phase::Render && !pass.transform_feedback && pass.blocks.empty() &&
                   pass.kernel.empty() && pass.cpu.empty() &&
                   pass.workspace_items == WorkspaceItems::None;
        }

        bool link(const Package &package,
            const Pass &pass,
            CompiledPass &gpu,
            ShaderCache &cache,
            std::vector<LinkedProgram> &program_cache,
            std::vector<GLuint> &owned,
            std::string &error) {
            const auto sources = raster_sources(package, pass);
            const auto &vertex_source = sources.vertex;
            const auto &fragment_source = sources.fragment;
            const bool share = shareable_program(package, pass);
            if (share) {
                const auto found =
                    std::ranges::find_if(program_cache, [&](const LinkedProgram &entry) {
                        return entry.vertex == vertex_source && entry.fragment == fragment_source &&
                               entry.phase == pass.phase &&
                               entry.transform_feedback == pass.transform_feedback &&
                               entry.varyings == pass.varyings && entry.inputs == pass.inputs &&
                               entry.blocks == pass.blocks &&
                               entry.cpu_parameters == pass.cpu_parameters &&
                               entry.outputs == pass.outputs;
                    });
                if (found != program_cache.end()) {
                    gpu.program = found->program;
                    gpu.linked_shared = true;
                    return true;
                }
            }
            const auto vertex = cache.get(GL_VERTEX_SHADER, vertex_source, error);
            if (vertex == 0) {
                return false;
            }
            const auto fragment = cache.get(GL_FRAGMENT_SHADER, fragment_source, error);
            if (fragment == 0) return false;
            gpu.program = glCreateProgram();
            if (gpu.program == 0) return fail(error, "cannot create shader program");
            owned.push_back(gpu.program);
            glAttachShader(gpu.program, vertex);
            glAttachShader(gpu.program, fragment);
            if (pass.transform_feedback) {
                std::vector<const GLchar *> names;
                names.reserve(pass.varyings.size());
                for (const auto &varying : pass.varyings) {
                    names.push_back(varying.c_str());
                }
                glTransformFeedbackVaryings(gpu.program,
                    static_cast<GLsizei>(names.size()),
                    names.data(),
                    GL_INTERLEAVED_ATTRIBS);
            }
            glLinkProgram(gpu.program);
            glDetachShader(gpu.program, vertex);
            glDetachShader(gpu.program, fragment);
            GLint status = GL_FALSE;
            glGetProgramiv(gpu.program, GL_LINK_STATUS, &status);
            if (status != GL_TRUE) return fail(error, "link: " + gl::shader_log(gpu.program, true));
            if (share) {
                program_cache.push_back({vertex_source,
                    fragment_source,
                    pass.phase,
                    pass.transform_feedback,
                    pass.varyings,
                    pass.inputs,
                    pass.blocks,
                    pass.cpu_parameters,
                    pass.outputs,
                    gpu.program});
            }
            return true;
        }

        bool reflect_attributes(
            const Mesh *mesh, GLuint program, CompiledPass &gpu, std::string &error) {
            GLint count = 0, max_name = 0;
            glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &count);
            glGetProgramiv(program, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &max_name);
            std::string name(static_cast<std::size_t>(max_name), '\0');
            for (GLint i = 0; i < count; ++i) {
                GLsizei length = 0;
                GLint elements = 0;
                GLenum type = 0;
                glGetActiveAttrib(program,
                    static_cast<GLuint>(i),
                    max_name,
                    &length,
                    &elements,
                    &type,
                    name.data());
                const std::string_view attribute(name.data(), length);
                if (attribute.starts_with("gl_")) {
                    continue;
                }
                const auto columns = float_columns(type);
                const GLint location = glGetAttribLocation(program, name.data());
                if (!mesh || columns == 0 || location < 0 || elements != 1) {
                    return fail(
                        error, "unbound or non-float vertex attribute: " + std::string(attribute));
                }
                for (unsigned column = 0; column < columns; ++column) {
                    if (std::ranges::none_of(mesh->attributes, [&](const Attribute &input) {
                            return input.location == static_cast<unsigned>(location) + column;
                        })) {
                        return fail(error, "missing mesh location for: " + std::string(attribute));
                    }
                    gpu.active_attributes |= std::uint32_t{1}
                                             << (static_cast<unsigned>(location) + column);
                }
            }
            return true;
        }

        bool reflect_feedback(const Package &package,
            const Pass &pass,
            const Mesh *mesh,
            GLuint program,
            const Limits &limits,
            std::string &error) {
            if (!pass.transform_feedback) {
                return true;
            }
            GLint count = 0;
            glGetProgramiv(program, GL_TRANSFORM_FEEDBACK_VARYINGS, &count);
            if (count != static_cast<GLint>(pass.varyings.size())) {
                return fail(error, "transform feedback varying count does not match the manifest");
            }
            std::size_t components = 0;
            for (GLint i = 0; i < count; ++i) {
                GLint elements = 0;
                GLenum type = 0;
                GLchar ignored_name[1]{};
                glGetTransformFeedbackVarying(
                    program, static_cast<GLuint>(i), 1, nullptr, &elements, &type, ignored_name);
                const auto width = float_components(type);
                if (width == 0 || elements < 1) {
                    return fail(error, "transform feedback requires float varying data");
                }
                components += static_cast<std::size_t>(elements) * width;
            }
            if (components > static_cast<std::size_t>(limits.feedback_components)) {
                return fail(error, "transform feedback exceeds GL interleaved component limit");
            }
            const unsigned primitiveSize = mesh->primitive == Primitive::Triangles ? 3U
                                           : mesh->primitive == Primitive::Lines   ? 2U
                                                                                   : 1U;
            if (mesh->count % primitiveSize != 0) {
                return fail(error, "transform feedback mesh must contain complete primitives");
            }
            const auto bytes =
                std::uint64_t{mesh->count} * mesh->instances * components * sizeof(float);
            const auto &destination = package.buffers[pass.feedback.index];
            if (bytes > destination.bytes) {
                return fail(error, "transform feedback output buffer is too small");
            }
            if (destination.lifetime == Lifetime::Transient && bytes != destination.bytes) {
                return fail(
                    error, "transform feedback must write every byte of a transient buffer");
            }
            return true;
        }

        bool reflect_uniforms(const Package &package,
            const Pass &pass,
            const Values &values,
            const Limits &limits,
            CompiledPass &gpu,
            std::string &error) {
            GLint count = 0, max_name = 0;
            glGetProgramiv(gpu.program, GL_ACTIVE_UNIFORMS, &count);
            glGetProgramiv(gpu.program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &max_name);
            std::string name(static_cast<std::size_t>(max_name), '\0');
            // GLES links per-stage sampler/UBO limits. The v3.0 uniform interface exposes
            // combined active samplers, not their originating shader stage.
            if (!gpu.linked_shared) glUseProgram(gpu.program);
            const auto samplerUnit = [&](Ref ref) -> std::optional<unsigned> {
                unsigned unit = 0;
                while (unit < gpu.sampler_count && gpu.samplers[unit] != ref) ++unit;
                if (unit == gpu.sampler_count) {
                    if (unit >= gpu.samplers.size() ||
                        unit >= static_cast<unsigned>(limits.samplers))
                        return std::nullopt;
                    gpu.samplers[gpu.sampler_count++] = ref;
                }
                return unit;
            };
            for (GLuint i = 0; i < static_cast<GLuint>(count); ++i) {
                GLint block = -1;
                glGetActiveUniformsiv(gpu.program, 1, &i, GL_UNIFORM_BLOCK_INDEX, &block);
                if (block >= 0 && !package.window_lifecycle) continue;
                GLsizei length = 0;
                GLint elements = 0;
                GLenum type = 0;
                glGetActiveUniform(
                    gpu.program, i, max_name, &length, &elements, &type, name.data());
                const std::string_view uniform(name.data(), length);
                if (block >= 0) {
                    if (float_columns(type) == 0)
                        return fail(error,
                            "window lifecycle uniform block member must be float data: " +
                                std::string(uniform));
                    continue;
                }
                const auto location = glGetUniformLocation(gpu.program, name.data());
                gpu.uses_environment |= package.environment.used();
                if (uniform == "hypr_interactions[0]" && package.environment.interactions &&
                    type == GL_FLOAT_VEC4 && elements > 0 &&
                    elements <= int(MAX_INTERACTIONS * 4)) {
                    gpu.interactions = location;
                    gpu.interaction_vectors = elements;
                    continue;
                }
                const auto *builtin = find_builtin_uniform(uniform);
                if (builtin && type == builtin->gl_type && elements == 1) {
                    if (const auto gate = gate_builtin_uniform(builtin->slot, package, pass, false);
                        !gate)
                        return fail(error, gate.error());
                    gpu.uniforms[builtin->slot] = location;
                    continue;
                }
                const auto parameter =
                    std::ranges::find(package.parameters, uniform, &Parameter::name);
                if (parameter != package.parameters.end() && elements == 1 &&
                    type == VALUE_TYPES[static_cast<unsigned>(parameter->initial.type)]) {
                    const auto index =
                        static_cast<unsigned>(parameter - package.parameters.begin());
                    if (!package.wasm.empty() &&
                        (package.window_lifecycle ||
                            std::ranges::any_of(package.passes, [&](const Pass &p) {
                                return std::ranges::find(p.cpu_parameters, index) !=
                                       p.cpu_parameters.end();
                            }))) {
                        gpu.cpu_parameters.emplace_back(location, index);
                    } else if (!gpu.linked_shared)
                        set_value(location, values[index]);
                    continue;
                }
                if (const auto sampled = field_sampler(package, pass, uniform)) {
                    if (type != field_sampler_type(sampled->second) || elements != 1)
                        return fail(error, "typed field sampler mismatch: " + std::string(uniform));
                    const auto unit = samplerUnit(sampled->first);
                    if (!unit)
                        return fail(
                            error, "active sampler bindings exceed the GLES texture unit limit");
                    if (!gpu.linked_shared) glUniform1i(location, static_cast<GLint>(*unit));
                    continue;
                }
                if (const auto sized = field_size(package, pass, uniform)) {
                    if (type != GL_INT_VEC3 || elements != 1)
                        return fail(
                            error, "field domain uniform must be ivec3: " + std::string(uniform));
                    const auto unit = samplerUnit(sized->first);
                    if (!unit)
                        return fail(
                            error, "active sampler bindings exceed the GLES texture unit limit");
                    if (!gpu.field_sizes) {
                        gpu.field_sizes =
                            std::make_unique<std::array<GLint, MAX_SHADER_SAMPLERS>>();
                        gpu.field_sizes->fill(-1);
                    }
                    (*gpu.field_sizes)[*unit] = location;
                    continue;
                }
                const auto input = std::ranges::find(pass.inputs, uniform, &Binding::name);
                const auto &environment = package.environment;
                std::optional<Ref> sampler;
                if (uniform == "hypr_source" &&
                    package.workspace_capture.profile == WorkspaceCaptureProfile::Legacy)
                    sampler = Ref{};
                else if (uniform == "hypr_destination" &&
                         package.workspace_capture.profile == WorkspaceCaptureProfile::Legacy)
                    sampler = Ref{ResourceKind::Destination};
                else if (uniform == "hypr_wallpaper_original" && environment.original)
                    sampler = Ref{ResourceKind::Original};
                else if (uniform == "hypr_wallpaper_processed" && environment.processed)
                    sampler = Ref{ResourceKind::Processed};
                else if (uniform == "hypr_environment_state" && environment.sample_state)
                    sampler = Ref{ResourceKind::EnvironmentState};
                else if (uniform == "hypr_disturbances" && environment.interactions &&
                         !environment.channel.empty())
                    sampler = Ref{ResourceKind::Disturbances};
                else if (uniform == "hypr_lower_scene" && package.window_lifecycle &&
                         pass.phase == Phase::Render && !pass.transform_feedback &&
                         !pass.outputs.empty() && pass.outputs.front().kind == ResourceKind::Output)
                    sampler = Ref{ResourceKind::LowerScene};

                else if (input != pass.inputs.end())
                    sampler = input->resource;
                if (!sampler || elements != 1) {
                    return fail(error, "unsupported or unmapped uniform: " + std::string(uniform));
                }
                const auto ref = *sampler;
                const bool volume = ref.kind == ResourceKind::Texture &&
                                    package.textures[ref.index].image_depth != 0;
                if (type != (volume ? GL_SAMPLER_3D : GL_SAMPLER_2D)) {
                    return fail(error, "unsupported or unmapped uniform: " + std::string(uniform));
                }
                const bool environmentRef = ref.kind == ResourceKind::Original ||
                                            ref.kind == ResourceKind::Processed ||
                                            ref.kind == ResourceKind::EnvironmentState ||
                                            ref.kind == ResourceKind::Disturbances;
                if (environmentRef && !package.supports(Event::Wallpaper) &&
                    pass.phase != Phase::Render) {
                    return fail(error,
                        "window packages can only sample the environment in their render phase");
                }
                unsigned unit = 0;
                while (unit < gpu.sampler_count && gpu.samplers[unit] != ref) {
                    ++unit;
                }
                if (unit == gpu.sampler_count) {
                    if (unit >= gpu.samplers.size() ||
                        unit >= static_cast<unsigned>(limits.samplers)) {
                        return fail(
                            error, "active sampler bindings exceed the GLES texture unit limit");
                    }
                    gpu.samplers[gpu.sampler_count++] = ref;
                }
                if (!gpu.linked_shared) glUniform1i(location, static_cast<GLint>(unit));
            }
            return true;
        }

        bool reflect_blocks(const Package &package,
            const Pass &pass,
            const Limits &limits,
            CompiledPass &gpu,
            std::string &error) {
            GLint count = 0, max_name = 0;
            glGetProgramiv(gpu.program, GL_ACTIVE_UNIFORM_BLOCKS, &count);
            if (count > limits.block_bindings || count > static_cast<GLint>(gpu.blocks.size())) {
                return fail(error, "active uniform blocks exceed the GLES binding limit");
            }
            glGetProgramiv(gpu.program, GL_ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH, &max_name);
            std::string name(static_cast<std::size_t>(max_name), '\0');
            for (GLuint i = 0; i < static_cast<GLuint>(count); ++i) {
                GLsizei length = 0;
                glGetActiveUniformBlockName(gpu.program, i, max_name, &length, name.data());
                const std::string_view block(name.data(), length);
                const auto binding = std::ranges::find(pass.blocks, block, &Binding::name);
                if (binding == pass.blocks.end()) {
                    return fail(error, "unmapped uniform block: " + std::string(block));
                }
                GLint bytes = 0;
                glGetActiveUniformBlockiv(gpu.program, i, GL_UNIFORM_BLOCK_DATA_SIZE, &bytes);
                if (bytes <= 0 || bytes > limits.block_bytes ||
                    static_cast<std::size_t>(bytes) >
                        package.buffers[binding->resource.index].bytes) {
                    return fail(
                        error, "uniform block exceeds its GLES/buffer size: " + std::string(block));
                }
                if (package.window_lifecycle && bytes % sizeof(float) != 0)
                    return fail(error,
                        "window lifecycle uniform block size must contain whole float lanes: " +
                            std::string(block));
                gpu.blocks[gpu.block_count++] = {binding->resource, bytes};
                if (!gpu.linked_shared) glUniformBlockBinding(gpu.program, i, i);
            }
            return true;
        }

        // ES 3.0 can query a named output's location but cannot enumerate or
        // query its type. Accept a deliberately small output declaration grammar.
        // Projected buffers are a host ABI, so implementation-defined block
        // layouts and preprocessor-dependent declarations are not portable.
        bool portable_window_blocks(std::string_view source, std::string &error) {
            constexpr std::string_view badLayout =
                "window lifecycle blocks require unconditional layout(std140) uniform declarations "
                "without preprocessor directives or packed/shared qualifiers";
            if (source.find('\\') != source.npos) return fail(error, badLayout);
            gl::Lexer lex{source};
            std::array<std::string_view, 6> previous{};
            for (auto tok = lex.next(); !tok.text.empty(); tok = lex.next()) {
                const auto token = tok.text;
                if (token == "#" || token == "packed" || token == "shared")
                    return fail(error, badLayout);
                if (token == "{" && previous[4] == "uniform" &&
                    (previous[0] != "layout" || previous[1] != "(" || previous[2] != "std140" ||
                        previous[3] != ")" || !gl::is_identifier(previous[5])))
                    return fail(error, badLayout);
                std::shift_left(previous.begin(), previous.end(), 1);
                previous.back() = token;
            }
            return lex.valid() || fail(error, badLayout);
        }

        bool reflect_outputs(const Pass &pass,
            GLuint program,
            const std::array<bool, MAX_TEXTURES> &requires_alpha,
            bool requires_final_alpha,
            std::string &error) {
            if (pass.transform_feedback) {
                return true;
            }
            constexpr std::string_view badOutput =
                "fragment outputs require unconditional layout(location=N) out float/vecN name;";
            constexpr std::array<std::string_view, 4> types{"float", "vec2", "vec3", "vec4"};
            constexpr std::array<std::string_view, 3> precision{"lowp", "mediump", "highp"};
            const auto isType = [&](std::string_view type) {
                return std::ranges::find(types, type) != types.end();
            };
            if (pass.fragment.find('\\') != std::string::npos) {
                return fail(error, "fragment source does not support line splicing");
            }
            gl::Lexer lex{pass.fragment};
            std::unordered_set<std::string_view> macros;
            std::array<std::string_view, MAX_TEXTURES> names{};
            std::array<std::string_view, 6> previous{};
            std::string_view paren_owner;
            unsigned braces = 0, parens = 0, conditional = 0;
            for (auto tok = lex.next(); !tok.text.empty(); tok = lex.next()) {
                auto token = tok.text;
                if (token == "#") {
                    gl::Lexer directive{lex.consume_line()};
                    const auto kind = directive.next().text;
                    if (kind == "if" || kind == "ifdef" || kind == "ifndef") {
                        ++conditional;
                    } else if (kind == "endif" && conditional != 0) {
                        --conditional;
                    } else if (kind == "define" || kind == "undef") {
                        const auto macro = directive.next().text;
                        if (!gl::is_identifier(macro) || macro == "out" || macro == "layout" ||
                            macro == "location" || isType(macro) ||
                            std::ranges::find(precision, macro) != precision.end()) {
                            return fail(error, "fragment macros cannot redefine output grammar");
                        }
                        macros.insert(macro);
                        for (auto t = directive.next().text; !t.empty();
                            t = directive.next().text) {
                            if (t == "out" || t == "#") {
                                return fail(
                                    error, "fragment macros cannot introduce output declarations");
                            }
                        }
                        if (!directive.valid()) {
                            return fail(error, "fragment macros must fit on one logical line");
                        }
                    } else if (kind != "elif" && kind != "else" && kind != "line" &&
                               kind != "pragma") {
                        return fail(error, "unsupported fragment preprocessor directive");
                    }
                    previous = {};
                    continue;
                }
                if (token == "out") {
                    if (parens != 0) {
                        // Ordinary function out parameters are not framebuffer declarations.
                        if (braces != 0 || parens != 1 || !gl::is_identifier(paren_owner) ||
                            macros.contains(paren_owner)) {
                            return fail(error, badOutput);
                        }
                    } else {
                        if (braces != 0 || conditional != 0 || previous[0] != "layout" ||
                            previous[1] != "(" || previous[2] != "location" || previous[3] != "=" ||
                            previous[5] != ")" || previous[4].empty()) {
                            return fail(error, badOutput);
                        }
                        unsigned slot = 0;
                        const auto number = previous[4];
                        const auto result =
                            std::from_chars(number.data(), number.data() + number.size(), slot);
                        auto type = lex.next().text;
                        if (std::ranges::find(precision, type) != precision.end()) {
                            type = lex.next().text;
                        }
                        const auto name = lex.next().text;
                        if (result.ec != std::errc{} ||
                            result.ptr != number.data() + number.size() ||
                            slot >= pass.outputs.size() || !names[slot].empty() || !isType(type) ||
                            !gl::is_identifier(name) || lex.next().text != ";") {
                            return fail(error, badOutput);
                        }
                        const auto output = pass.outputs[slot];
                        const bool alphaRequired =
                            pass.blend >= BlendMode::DestinationIn ||
                            (output.kind == ResourceKind::Output ? requires_final_alpha
                                                                 : requires_alpha[output.index]);
                        if (alphaRequired && type != "vec4")
                            return fail(error,
                                "attachments used by alpha-dependent blend modes require vec4 "
                                "fragment outputs");
                        names[slot] = name;
                        token = ";";
                    }
                } else if (token == "(") {
                    if (parens++ == 0) {
                        paren_owner = previous.back();
                    }
                } else if (token == ")" && parens != 0) {
                    --parens;
                } else if (token == "{") {
                    ++braces;
                } else if (token == "}" && braces != 0) {
                    --braces;
                }
                std::shift_left(previous.begin(), previous.end(), 1);
                previous.back() = token;
            }
            for (std::size_t i = 0; i < pass.outputs.size(); ++i) {
                const auto name = names[i];
                if (!lex.valid() || name.empty() || macros.contains(name) ||
                    glGetFragDataLocation(program, std::string(name).c_str()) !=
                        static_cast<GLint>(i)) {
                    return fail(error,
                        "fragment output is missing, inactive, or macro-defined at location " +
                            std::to_string(i));
                }
            }
            return true;
        }

        // Probe actual framebuffer format combinations with one texel per unique
        // slot/format, before uploading immutable assets or sizing any instance.
        struct FormatProbe {
            static constexpr auto FORMATS = static_cast<unsigned>(Format::RGBA32F) + 1;
            const GLint PRIOR_FRAMEBUFFER = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            const GLint PRIOR_TEXTURE = integer(GL_TEXTURE_BINDING_2D);
            std::array<std::array<GLuint, FORMATS>, MAX_TEXTURES> textures{};
            std::array<GLuint, MAX_TEXTURES> attached{};
            GLuint framebuffer = 0;
            unsigned slots = 0;

            ~FormatProbe() {
                if (framebuffer != 0) {
                    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PRIOR_FRAMEBUFFER);
                    glBindTexture(GL_TEXTURE_2D, PRIOR_TEXTURE);
                    glDeleteFramebuffers(1, &framebuffer);
                    for (const auto &row : textures) {
                        glDeleteTextures(FORMATS, row.data());
                    }
                }
            }

            bool check(
                const Package &package, const Pass &pass, Statistics &stats, std::string &error) {
                if (framebuffer == 0) {
                    glGenFramebuffers(1, &framebuffer);
                    if (framebuffer == 0) {
                        return fail(error, "cannot create GLES framebuffer format probe");
                    }
                    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
                }
                const auto outputs = static_cast<unsigned>(pass.outputs.size());
                std::array<GLenum, MAX_TEXTURES> draw{};
                for (unsigned i = 0; i < std::max(slots, outputs); ++i) {
                    const auto point = GL_COLOR_ATTACHMENT0 + i;
                    GLuint name = 0;
                    if (i < outputs) {
                        const auto format = package.textures[pass.outputs[i].index].format;
                        auto &saved = textures[i][static_cast<unsigned>(format)];
                        if (saved == 0) {
                            const auto pixel = pixel_format(format);
                            glGenTextures(1, &saved);
                            glBindTexture(GL_TEXTURE_2D, saved);
                            glTexStorage2D(GL_TEXTURE_2D, 1, pixel.internal, 1, 1);
                            if (!gl_ok(error, "allocating GLES format probe")) {
                                return false;
                            }
                            count_storage(stats, pixel.bytes);
                        }
                        name = saved;
                        draw[i] = point;
                    }
                    if (name != attached[i]) {
                        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, point, GL_TEXTURE_2D, name, 0);
                        attached[i] = name;
                    }
                }
                slots = outputs;
                glDrawBuffers(static_cast<GLsizei>(slots), draw.data());
                if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    return fail(
                        error, "unsupported GLES framebuffer format/MRT combination: " + pass.name);
                }
                return gl_ok(error, "checking GLES framebuffer format probe");
            }
        };

        using UploadVolume = void(GL_APIENTRY *)(
            GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);

        bool upload_window_volume(
            UploadVolume upload, const Texture &texture, GLuint &name, std::string &error) {
            const auto previous = integer(GL_TEXTURE_BINDING_3D);
            const auto alignment = integer(GL_UNPACK_ALIGNMENT);
            glGenTextures(1, &name);
            if (!name) return fail(error, "cannot allocate GLES 2.0 volume");
            glBindTexture(GL_TEXTURE_3D, name);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            upload(GL_TEXTURE_3D,
                0,
                GL_LUMINANCE,
                texture.image_width,
                texture.image_height,
                texture.image_depth,
                0,
                GL_LUMINANCE,
                GL_UNSIGNED_BYTE,
                texture.image.data());
            const auto filter = texture.linear ? GL_LINEAR : GL_NEAREST;
            const auto wrap = texture.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, filter);
            for (const auto axis : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R})
                glTexParameteri(GL_TEXTURE_3D, axis, wrap);
            glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
            glBindTexture(GL_TEXTURE_3D, previous);
            return gl_ok(error, "uploading GLES 2.0 volume");
        }

        // GLES 2.0 admission: the direct raster path executes an ordered chain of
        // color-only raster passes (initialize, update and render phases, with
        // optional iterations) that ends in one final default-quad pass writing
        // the borrowed output. Persistent and ping-pong render-target textures
        // carry state across frames. Every other phase, resource or profile
        // declines precisely; nothing unsupported is approximated.
        [[nodiscard]] std::expected<void, std::string> gles2_raster_gate(const Package &package) {
            if (package.passes.empty()) return std::unexpected("GLES 2.0 requires a raster pass");
            const auto &window = package.window_lifecycle;
            if (window && (window->worker_version || !window->gpu_update ||
                              !window->gpu_update->extent_parameters || !package.meshes.empty() ||
                              !package.fields.empty()))
                return std::unexpected(
                    "GLES 2.0 requires a synchronous window with a fixed GPU grid");
            std::array<bool, MAX_TEXTURES> written{};
            const std::size_t finalIndex = package.passes.size() - 1;
            for (std::size_t i = 0; i < package.passes.size(); ++i) {
                const auto &pass = package.passes[i];
                if (window && i < window->raster_begin() && !pass.cpu.empty()) continue;
                if (window && (pass.depth_test != DepthTest::Disabled ||
                                  (i != finalIndex && pass.phase != Phase::Update)))
                    return std::unexpected("GLES 2.0 window grid requires color-only updates");
                if (pass.compute || pass.transform_feedback || !pass.cpu.empty() ||
                    !pass.kernel.empty())
                    return std::unexpected(
                        pass.name + ": GLES 2.0 requires a color-only raster pass");
                if (i == finalIndex && (pass.phase != Phase::Render || pass.iterations != 1))
                    return std::unexpected(
                        pass.name + ": the final GLES 2.0 pass must be a single render iteration");
                for (const auto &input : pass.inputs) {
                    if (input.resource.kind != ResourceKind::Texture) continue;
                    const auto &texture = package.textures[input.resource.index];
                    const bool aliases = std::ranges::any_of(pass.outputs, [&](Ref output) {
                        return output.kind == ResourceKind::Texture &&
                               output.index == input.resource.index;
                    });
                    if (aliases && !texture.ping_pong)
                        return std::unexpected(
                            pass.name + ": GLES 2.0 cannot sample a texture it also writes");
                    // Transient storage must be produced earlier in the frame;
                    // persistent storage keeps the previous frame (zeros first).
                    if (!texture.image_depth && texture.lifetime == Lifetime::Transient &&
                        !written[input.resource.index])
                        return std::unexpected(pass.name + ": GLES 2.0 texture input '" +
                                               texture.name +
                                               "' must be an immutable volume or written by an "
                                               "earlier pass");
                }
                if (i == finalIndex) {
                    if (pass.outputs.size() != 1 ||
                        pass.outputs.front().kind != ResourceKind::Output)
                        return std::unexpected(
                            pass.name + ": the last GLES 2.0 pass must write the final output");
                    continue;
                }
                if (pass.outputs.empty())
                    return std::unexpected(
                        pass.name + ": an intermediate GLES 2.0 pass must write a texture");
                for (const Ref output : pass.outputs) {
                    if (output.kind != ResourceKind::Texture ||
                        output.side != (package.textures[output.index].ping_pong ? Side::Write
                                                                                 : Side::Single) ||
                        package.textures[output.index].image_depth)
                        return std::unexpected(
                            pass.name +
                            ": an intermediate GLES 2.0 pass must write a 2D render-target "
                            "texture on its declared side");
                    written[output.index] = true;
                }
            }
            if (package.workspace_capture.profile != WorkspaceCaptureProfile::Legacy)
                return std::unexpected(
                    "workspace capture beyond legacy is outside the GLES 2.0 direct raster path");
            if (package.workspace_capture.scene != WorkspaceScene::None)
                return std::unexpected(
                    "workspace scene capture is outside the GLES 2.0 direct raster path");
            if (package.environment.used() || !package.environment.channel.empty() ||
                package.environment.settle_ms != 0)
                return std::unexpected(
                    "environment bindings are outside the GLES 2.0 direct raster path");
            if (package.event_capabilities)
                return std::unexpected(
                    "window event capabilities are outside the GLES 2.0 direct raster path");
            if (!window && !package.wasm.empty())
                return std::unexpected("CPU modules are outside the GLES 2.0 direct raster path");
            for (const auto &field : package.fields) {
                if (field.type.scalar != compute::Element::Uint || field.type.lanes < 1 ||
                    field.type.lanes > 4)
                    return std::unexpected("GLES 2.0 raster field '" + field.name +
                                           "' is not a packed unsigned 32-bit field");
                if (field.lifetime != Lifetime::Persistent || field.ping_pong)
                    return std::unexpected("GLES 2.0 raster field '" + field.name +
                                           "' must be persistent and single-sided");
                if (field.scale.has_value())
                    return std::unexpected(
                        "GLES 2.0 raster field '" + field.name + "' cannot be scaled");
            }
            for (const auto &texture : package.textures) {
                if ((!texture.image_depth && texture.first_owner_extent != window.has_value()) ||
                    (!texture.image.empty() && !texture.image_depth))
                    return std::unexpected("GLES 2.0 texture '" + texture.name +
                                           "' is not a render target or immutable R8 volume");
            }
            if (!package.buffers.empty())
                return std::unexpected("buffers are outside the GLES 2.0 direct raster path");
            for (const auto &mesh : package.meshes) {
                if (!mesh.attributes.empty())
                    return std::unexpected("mesh '" + mesh.name + "' has vertex attributes");
                if (!mesh.indices.empty() || mesh.index_stream)
                    return std::unexpected("mesh '" + mesh.name +
                                           "': indexed meshes are outside the GLES 2.0 direct "
                                           "raster path");
                if (mesh.instances != 1)
                    return std::unexpected("mesh '" + mesh.name +
                                           "': instanced meshes are outside the GLES 2.0 direct "
                                           "raster path");
                if (mesh.draw_count_parameter >= 0 || mesh.draw_instances_parameter >= 0)
                    return std::unexpected("mesh '" + mesh.name +
                                           "': draw-count meshes are outside the GLES 2.0 direct "
                                           "raster path");
            }
            if (!package.continuations.empty())
                return std::unexpected("continuations are outside the GLES 2.0 direct raster path");
            return {};
        }

    }  // namespace

    // Prepare the actual authored pass graph and publish it only after each
    // linked variant is ready. Intermediate color storage belongs to Instance.
    bool Program::Impl::prepare_gles2_raster(Package &package,
        const Values &values,
        std::string &error,
        compute::GlResolver compute_resolver,
        std::shared_ptr<void> compute_owner,
        std::shared_ptr<Impl> &out,
        std::span<const std::pair<std::string, compute::SampledField>> field_bindings) {
        if (const auto gate = gles2_raster_gate(package); !gate) {
            return fail(error, gate.error());
        }
        std::unordered_set<std::string> bound_field_names;
        for (const auto &[name, record] : field_bindings) {
            if (!bound_field_names.insert(name).second)
                return fail(error, "field '" + name + "' is bound twice");
            if (!record.alive())
                return fail(error, "bound field '" + name + "' is expired or released");
            const auto field = std::ranges::find_if(
                package.fields, [&](const auto &candidate) { return candidate.name == name; });
            if (field == package.fields.end())
                return fail(error, "bound field '" + name + "' is not declared in the package");
            if (record.desc !=
                compute::FieldDesc{field->type, field->domain.value_or(compute::Domain{})})
                return fail(error,
                    "bound field '" + name + "' does not match the declared type and extent");
            const auto domain = field->domain.value_or(compute::Domain{});
            if (record.width != domain.x || record.height != domain.y ||
                record.physical_width != domain.x * field->type.lanes ||
                record.lanes != field->type.lanes)
                return fail(error,
                    "bound field '" + name + "' extent or lanes do not match the declaration");
        }
        const gl::EglContextId ownerContext{eglGetCurrentDisplay(), eglGetCurrentContext()};
        if (compute_resolver.is_current ? !compute_resolver.is_current(compute_resolver.owner)
                                        : !ownerContext.valid()) {
            return fail(error, "GLES 2.0 preparation requires a live owner context");
        }
        const auto caps = gl::current_gles2_capabilities();
        if (!caps.fragment_highp_float) {
            return fail(error,
                "fragment highp float is unsupported "
                "(GL_FRAGMENT_PRECISION_HIGH / glGetShaderPrecisionFormat)");
        }
        if (!gl_ok(error, "entering GLES 2.0 program preparation")) return false;
        Limits limits;
        limits.texture = integer(GL_MAX_TEXTURE_SIZE);
        glGetIntegerv(GL_MAX_VIEWPORT_DIMS, limits.viewport.data());
        if (caps.draw_buffers.available) {
            // ES2 queries the extension-specific limits, not the ES3 core
            // tokens (the latter are invalid on a core ES2 context).
            limits.draw_buffers = integer(0x8824);  // GL_MAX_DRAW_BUFFERS_EXT
            limits.color_attachments = integer(0x8CDF);  // GL_MAX_COLOR_ATTACHMENTS_EXT
        }
        if (!gl_ok(error, "querying GLES 2.0 draw limits") ||
            !can_replace_bound_program(static_cast<GLuint>(integer(GL_CURRENT_PROGRAM)), error))
            return false;

        auto impl = std::make_shared<Impl>(std::move(package), values, std::move(compute_owner));
        impl->owner_context = ownerContext;
        impl->owner_resolver = compute_resolver;
        impl->non_egl_owner_proved = !ownerContext.valid();
        impl->limits = limits;
        if (impl->PACKAGE.window_lifecycle) {
            auto wasm = prepare_package_wasm(impl->PACKAGE);
            if (!wasm) return fail(error, wasm.error());
            impl->cpu_module = std::move(wasm->module);
            impl->capture_export_index = wasm->capture_export;
            for (std::size_t i = 0; i < impl->PACKAGE.passes.size(); ++i)
                impl->passes[i].cpu_function = wasm->pass_exports[i];
        }
        UploadVolume upload_volume = nullptr;
        if (impl->PACKAGE.window_lifecycle) {
            const auto *raw = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
            const std::string_view extensions = raw ? raw : "";
            if (!gl::has_extension(extensions, "GL_EXT_texture_rg") &&
                std::ranges::any_of(impl->PACKAGE.textures, [](const Texture &t) {
                    return t.format == Format::R16F || t.format == Format::RG16F;
                }))
                return fail(
                    error, "GLES 2.0 single and dual channel targets require GL_EXT_texture_rg");
            if (gl::has_extension(extensions, "GL_OES_texture_3D")) {
                const auto maxSizeValue = static_cast<unsigned>(integer(GL_MAX_3D_TEXTURE_SIZE));
                if (std::ranges::all_of(impl->PACKAGE.textures, [&](const Texture &t) {
                        return !t.image_depth ||
                               (t.image_width <= maxSizeValue && t.image_height <= maxSizeValue &&
                                   t.image_depth <= maxSizeValue &&
                                   (caps.texture_npot.available ||
                                       (std::has_single_bit(t.image_width) &&
                                           std::has_single_bit(t.image_height) &&
                                           std::has_single_bit(t.image_depth))));
                    }))
                    upload_volume =
                        reinterpret_cast<UploadVolume>(eglGetProcAddress("glTexImage3DOES"));
            }
        }
        auto &raster = impl->gles2_raster.emplace();
        raster.capabilities = caps;
        raster.bound_fields.assign(field_bindings.begin(), field_bindings.end());
        raster.variants.reserve(impl->PACKAGE.passes.size());
        std::array<std::optional<gl::Gles2TextureAtlasLayout>, MAX_TEXTURES> volume_layouts;
        std::vector<Gles2SidecarVolumeBinding> volume_bindings;
        bool native_volume_uploaded = false;
        const auto reflectsSampler = [](const Gles2SidecarOutcome &stage, std::string_view name) {
            return std::ranges::any_of(stage.bindings, [&](const auto &binding) {
                return binding.kind == Gles2SidecarBindingKind::Sampler && binding.name == name;
            });
        };
        for (std::size_t i = 0; i < impl->PACKAGE.passes.size(); ++i) {
            const auto &pass = impl->PACKAGE.passes[i];
            if (!pass.cpu.empty()) {
                raster.variant_counts[i] = 0;
                continue;
            }
            volume_bindings.clear();
            for (const auto &binding : pass.inputs) {
                if (binding.resource.kind != ResourceKind::Texture) continue;
                const auto index = binding.resource.index;
                const auto &texture = impl->PACKAGE.textures[index];
                if (!texture.image_depth) continue;
                const auto wrap =
                    texture.repeat ? gl::Gles2VolumeWrap::Repeat : gl::Gles2VolumeWrap::ClampToEdge;
                const gl::Gles2VolumeDescriptor volume{.width = texture.image_width,
                    .height = texture.image_height,
                    .depth = texture.image_depth,
                    .filter = texture.linear ? gl::Gles2VolumeFilter::Linear
                                             : gl::Gles2VolumeFilter::Nearest,
                    .wrap = {wrap, wrap, wrap}};
                auto &layout = volume_layouts[index];
                if (!layout) {
                    auto planned = gl::plan_gles2_texture_atlas(
                        volume, static_cast<std::uint32_t>(limits.texture));
                    if (!planned)
                        return fail(
                            error, "GLES 2.0 volume '" + texture.name + "': " + planned.error());
                    layout = *planned;
                }
                volume_bindings.push_back({binding.name, volume, *layout});
            }
            std::vector<Gles2SidecarPackedFieldBinding> packed_bindings;
            std::deque<std::string> packed_names;
            for (const auto &binding : pass.inputs) {
                if (binding.resource.kind != ResourceKind::Field) continue;
                packed_names.push_back(packed_field_sampler_name(binding.name));
                packed_bindings.push_back({std::string_view{packed_names.back()},
                    impl->PACKAGE.fields[binding.resource.index].type.lanes});
            }
            const auto sources = raster_sources(impl->PACKAGE, pass);
            Gles2SidecarSourceRequest request;
            request.volume_atlases = volume_bindings;
            request.packed_fields = packed_bindings;
            request.vertex_source = sources.vertex;
            request.fragment_source = sources.fragment;
            request.pass = pass.name;
            request.vertex_label = "vertex";
            request.fragment_label = "fragment";
            request.is_es = caps.is_es;
            request.major_version = static_cast<std::uint8_t>(caps.major_version);
            request.minor_version = static_cast<std::uint8_t>(caps.minor_version);
            request.fragment_highp_float = caps.fragment_highp_float;
            request.vertex_uint32_prelude_supported = caps.vertex_uint32_prelude_supported;
            request.fragment_uint32_prelude_supported = caps.fragment_uint32_prelude_supported;
            request.standard_derivatives_available = caps.standard_derivatives.available;
            request.shader_texture_lod_available = caps.shader_texture_lod.available;
            request.draw_buffers_available = caps.draw_buffers.available;
            const auto prepareVariant = [&](Gles2SidecarOutcome vertex,
                                            Gles2SidecarOutcome fragment) {
                if (!vertex.admitted()) return fail(error, "GLES 2.0 sidecar: " + vertex.reason);
                if (!fragment.admitted())
                    return fail(error, "GLES 2.0 sidecar: " + fragment.reason);
                // Older sidecars emit only the atlas helper. Keep using that layout
                // unless an earlier pass already committed to native volume storage.
                if (upload_volume) {
                    for (const auto *stage : {&vertex, &fragment}) {
                        if (stage->source.contains("#ifdef HYPRIMATE_NATIVE_VOLUME")) continue;
                        for (const auto &binding : pass.inputs) {
                            if (binding.resource.kind != ResourceKind::Texture ||
                                !volume_layouts[binding.resource.index] ||
                                !reflectsSampler(*stage, binding.name))
                                continue;
                            if (native_volume_uploaded)
                                return fail(error, "inconsistent GLES 2.0 volume shader variants");
                            upload_volume = nullptr;
                        }
                    }
                }
                if (impl->PACKAGE.window_lifecycle && !volume_bindings.empty()) {
                    for (auto *stage : {&vertex, &fragment}) {
                        if (!stage->source.contains("#ifdef HYPRIMATE_NATIVE_VOLUME")) continue;
                        if (!upload_volume) {
                            stage->source.insert(
                                stage->source.find('\n') + 1, "#define HYPRIMATE_GRID_R8 1\n");
                            continue;
                        }
                        stage->source.insert(stage->source.find('\n') + 1,
                            "#extension GL_OES_texture_3D : require\n"
                            "#define HYPRIMATE_NATIVE_VOLUME(tex, fn) uniform highp sampler3D tex; "
                            "float fn(sampler2D atlas, vec3 coord) { return texture3D(tex, "
                            "coord).r; }\n");
                    }
                }
                for (const auto &binding : pass.inputs) {
                    if (binding.resource.kind != ResourceKind::Texture ||
                        !volume_layouts[binding.resource.index] ||
                        (!reflectsSampler(vertex, binding.name) &&
                            !reflectsSampler(fragment, binding.name)))
                        continue;
                    const auto index = binding.resource.index;
                    auto &name = impl->assets[index];
                    if (name) continue;
                    const auto &texture = impl->PACKAGE.textures[index];
                    if (upload_volume) {
                        native_volume_uploaded = true;
                        const auto bytes = texture.image.size();
                        if (bytes > MAX_INSTANCE_BYTES - impl->immutable_asset_bytes)
                            return fail(error, "GLES 2.0 volume exceeds shader storage budget");
                        if (!upload_window_volume(upload_volume, texture, name, error))
                            return false;
                        count_storage(impl->stats, bytes);
                        impl->stats.upload_bytes += bytes;
                        impl->immutable_asset_bytes += bytes;
                        continue;
                    }
                    const auto &layout = *volume_layouts[index];
                    const auto bytes = std::size_t{layout.atlas_width} * layout.atlas_height;
                    if (bytes > MAX_INSTANCE_BYTES - impl->immutable_asset_bytes)
                        return fail(
                            error, "GLES 2.0 volume atlases exceed the shader storage budget");
                    std::vector<std::uint8_t> atlas(bytes);
                    if (auto repacked = gl::repack_gles2_volume_r8(texture.image,
                            texture.image_width,
                            texture.image_height,
                            texture.image_depth,
                            layout,
                            atlas);
                        !repacked)
                        return fail(error, repacked.error());
                    const auto uploaded = gl::upload_gles2_texture_atlas(0, layout, atlas);
                    if (!uploaded) return fail(error, uploaded.error());
                    name = *uploaded;
                    count_storage(impl->stats, bytes);
                    impl->stats.upload_bytes += bytes;
                    impl->immutable_asset_bytes += bytes;
                }
                std::vector<SampledFieldView> field_views;
                for (const auto &binding : pass.inputs) {
                    if (binding.resource.kind != ResourceKind::Field) continue;
                    const auto &field = impl->PACKAGE.fields[binding.resource.index];
                    const auto name = packed_field_sampler_name(binding.name);
                    const auto record = std::ranges::find_if(field_bindings,
                        [&](const auto &entry) { return entry.first == binding.name; });
                    if (record == field_bindings.end())
                        return fail(error, "field '" + name + "' has no bound sampling record");
                    const auto domain = field.domain.value_or(compute::Domain{});
                    field_views.push_back({name,
                        record->second.texture,
                        {domain.x, domain.y},
                        {domain.x * field.type.lanes, domain.y},
                        field.type.lanes});
                }
                auto prepared = Gles2RasterPass::prepare(caps,
                    impl->PACKAGE,
                    pass,
                    vertex,
                    fragment,
                    std::span<const GLuint>{impl->assets}.first(impl->PACKAGE.textures.size()),
                    std::span<const SampledFieldView>{field_views});
                if (!prepared) {
                    (void)gl::clear_preexisting_gl_errors();
                    return fail(error, prepared.error());
                }
                impl->uses_destination |= prepared->uses_destination();
                raster.variants.push_back(std::move(*prepared));
                ++raster.variant_counts[i];
                return true;
            };
            const auto outputs = pass.outputs.size();
            if (outputs > 1 && (!caps.draw_buffers.available ||
                                   outputs > static_cast<std::size_t>(std::min(
                                                 limits.draw_buffers, limits.color_attachments)))) {
                request.draw_buffers_available = false;
                const auto split = translate_gles2_mrt_sources_via_sidecar(request);
                if (!split.vertex.admitted())
                    return fail(error, "GLES 2.0 sidecar: " + split.vertex.reason);
                if (split.variants.size() != outputs)
                    return fail(error,
                        pass.name +
                            ": GLES 2.0 MRT output count does not match its declared attachments");
                for (std::size_t j = 0; j < outputs; ++j) {
                    if (split.variants[j].location != j)
                        return fail(error,
                            pass.name +
                                ": GLES 2.0 MRT output locations must be contiguous from zero");
                    if (!prepareVariant(split.vertex, split.variants[j].fragment)) return false;
                }
            } else {
                const auto [vertex, fragment] = translate_gles2_sources_via_sidecar(request);
                if (!prepareVariant(vertex, fragment)) return false;
            }
        }
        if (!gl_ok(error, "restoring caller state after GLES 2.0 program preparation"))
            return false;
        const auto &last = impl->PACKAGE.passes.back();
        const auto builtin = default_vertex();
        const bool fullscreen = last.vertex == builtin ||
                                (last.vertex.size() == builtin.size() + 1 &&
                                    last.vertex.front() == '\n' && last.vertex.ends_with(builtin));
        impl->final_is_last = true;
        impl->final_draws = 1;
        impl->final_source_over =
            last.blend == BlendMode::Premultiplied || (last.blend == BlendMode::None && fullscreen);
        impl->uses_frag_coord = last.fragment.find("gl_FragCoord") != std::string::npos;
        out = std::move(impl);
        return true;
    }

    bool Program::Impl::direct() const noexcept {
        return !PACKAGE.window_lifecycle &&
               PACKAGE.workspace_capture.profile == WorkspaceCaptureProfile::Legacy &&
               final_draws > 0 && final_is_last && final_source_over && !uses_frag_coord;
    }
    Program::Impl::Impl(Package spec, const Values &resolved_values, std::shared_ptr<void> owner)
        : PACKAGE(std::move(spec)), values(resolved_values), compute_owner(std::move(owner)) {
    }
    bool Program::Impl::owner_context_is_current() const noexcept {
        // A resolver can veto EGL identity, but it cannot substitute a different EGL context.
        return (owner_context.valid() ? owner_context.current() : non_egl_owner_proved) &&
               (!owner_resolver.is_current || owner_resolver.is_current(owner_resolver.owner));
    }
    void Program::Impl::abandon_owner_resources() noexcept {
        armed = false;
        if (compute_device) compute_device->abandon();
        spares.clear();
        if (gles2_raster)
            for (auto &pass : gles2_raster->variants) pass.abandon();
    }
    Program::Impl::~Impl() {
        if (!armed || !owner_context_is_current()) abandon_owner_resources();
        compute_device.reset();
        if (!armed) {
            return;
        }
        if (gles2_raster) {
            if (!PACKAGE.textures.empty())
                glDeleteTextures(static_cast<GLsizei>(PACKAGE.textures.size()), assets.data());
            // The prepared ES2 variants release their own program and vertex data.
            return;
        }
        for (const auto &spare : spares) glDeleteTextures(1, &spare.name);
        for (const auto program : owned_programs) {
            if (program != 0) glDeleteProgram(program);
        }
        glDeleteTextures(static_cast<GLsizei>(assets.size()), assets.data());
        glDeleteBuffers(static_cast<GLsizei>(elements.size()), elements.data());
        if (source_sampler != 0) glDeleteSamplers(1, &source_sampler);
        if (workspace_mip_sampler != 0) glDeleteSamplers(1, &workspace_mip_sampler);
    }
    bool Program::Impl::prepare(const Values &values,
        GlResolver resolver,
        compute::GlResolver compute_resolver,
        compute::Backend backend,
        std::string &error) {
        owner_context = {eglGetCurrentDisplay(), eglGetCurrentContext()};
        owner_resolver = compute_resolver;
        non_egl_owner_proved = !owner_context.valid() && owner_resolver.is_current &&
                               owner_resolver.is_current(owner_resolver.owner);
        limits.query();
        if (!color.configure(limits, resolver)) {
            return fail(error, "indexed GLES draw buffer state requires a GL procedure resolver");
        }
        if (color.indexed()) {
            // Do not mutate indexed host state if an advertised driver API
            // cannot actually query it.
            (void)color.mask(0);
            (void)color.get(GL_BLEND_EQUATION_RGB, 0);
            (void)color.enabled_slot(GL_BLEND, 0);
            if (!gl_ok(error, "querying indexed GLES draw buffer state")) {
                return false;
            }
        }
        const auto &spec = PACKAGE;
        std::array<bool, MAX_TEXTURES> requires_alpha{};
        for (const auto &pass : spec.passes) {
            if (pass.blend < BlendMode::DestinationIn || pass.clear) continue;
            for (const auto output : pass.outputs) {
                // Validation permits only the preserving lifecycle DestinationOver exception
                // on $output. Its earlier writers must also supply defined alpha.
                if (output.kind == ResourceKind::Output)
                    requires_final_alpha = true;
                else
                    requires_alpha[output.index] = true;
            }
        }
        if (!spec.wasm.empty()) {
            auto prepared_wasm = prepare_package_wasm(spec);
            if (!prepared_wasm) return fail(error, prepared_wasm.error());
            cpu_module = std::move(prepared_wasm->module);
            capture_export_index = prepared_wasm->capture_export;
            for (std::size_t i = 0; i < spec.passes.size(); ++i)
                passes[i].cpu_function = prepared_wasm->pass_exports[i];
        }
        GLint max_volume_size = 0;
        if (std::ranges::any_of(
                spec.textures, [](const Texture &texture) { return texture.image_depth != 0; })) {
            max_volume_size = integer(GL_MAX_3D_TEXTURE_SIZE);
        }
        for (const auto &texture : spec.textures) {
            if (texture.linear && pixel_format(texture.format).type == GL_FLOAT &&
                !limits.float_linear) {
                return fail(
                    error, "32-bit float linear texture filtering is unsupported: " + texture.name);
            }
            const auto maxSize = texture.image_depth ? max_volume_size : limits.texture;
            if (texture.image_width > static_cast<unsigned>(maxSize) ||
                texture.image_height > static_cast<unsigned>(maxSize) ||
                texture.image_depth > static_cast<unsigned>(maxSize)) {
                return fail(error, "asset exceeds GLES texture size: " + texture.name);
            }
        }
        for (std::size_t mesh_index = 0; mesh_index < spec.meshes.size(); ++mesh_index) {
            const auto &mesh = spec.meshes[mesh_index];
            if (!mesh.indices.empty()) {
                auto &prefix = prefix_max_indices[mesh_index];
                if (spec.window_lifecycle && mesh.draw_count_parameter >= 0) {
                    prefix.reserve(mesh.indices.size());
                    std::uint32_t maximum = 0;
                    for (const auto index : mesh.indices) {
                        maximum = std::max(maximum, index);
                        prefix.push_back(maximum);
                    }
                    max_indices[mesh_index] = prefix.back();
                } else {
                    max_indices[mesh_index] = *std::ranges::max_element(mesh.indices);
                }
            }
            if (std::ranges::any_of(mesh.attributes, [&](const Attribute &attr) {
                    return attr.location >= static_cast<unsigned>(limits.attributes);
                })) {
                return fail(error, "mesh exceeds GLES vertex attribute limit: " + mesh.name);
            }
            if ((mesh.index_stream && static_cast<GLint64>(mesh.count - 1) > limits.index) ||
                (!mesh.indices.empty() && max_indices[mesh_index] > limits.index)) {
                return fail(error, "mesh exceeds GLES element index limit: " + mesh.name);
            }
        }
        if (!spec.fields.empty()) {
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
            if (compute::fixture::cpu_requested()) {
                auto workload = compute::fixture::match_workload(spec);
                if (!workload) return fail(error, workload.error());
                benchmark_workload = *workload;
            }
#endif
            compute_device = std::make_unique<compute::Device>();
            compute_only_simulation = std::ranges::all_of(spec.passes, [](const Pass &pass) {
                return pass.phase == Phase::Render || !pass.kernel.empty();
            });
            compute_kernels.reserve(std::ranges::count_if(
                spec.passes, [](const Pass &pass) { return !pass.kernel.empty(); }));
            if (auto initialized = compute_device->initialize(compute_resolver, backend);
                !initialized) {
                return fail(error, "compute device: " + initialized.error());
            }
        }
        ShaderCache shader_cache;
        std::vector<LinkedProgram> program_cache;
        owned_programs.reserve(spec.passes.size());
        for (std::size_t i = 0; i < spec.passes.size(); ++i) {
            const auto &pass = spec.passes[i];
            auto &gpu = passes[i];
            if (!pass.cpu.empty()) continue;
            const auto *mesh = pass_mesh(spec, pass);
            if (!pass.kernel.empty()) {
                if (!compute_device) {
                    return fail(error, "compute pass without field resources: " + pass.name);
                }
                const auto descriptor = kernel_descriptor(spec, pass);
                auto kernel = compute_device->prepare(descriptor);
                if (!kernel) return fail(error, pass.name + ": " + kernel.error());
                gpu.kernel = std::make_unique<CompiledKernel>(
                    CompiledKernel{std::move(*kernel), compute_kernels.size()});
                compute_kernels.emplace_back(std::cref(gpu.kernel->kernel));
                continue;
            }
            if (pass.outputs.size() > static_cast<std::size_t>(limits.draw_buffers) ||
                pass.outputs.size() > static_cast<std::size_t>(limits.color_attachments)) {
                return fail(error, "MRT exceeds GLES draw buffer / attachment limit: " + pass.name);
            }
            if (pass.transform_feedback && (!mesh || !mesh->indices.empty() || mesh->index_stream ||
                                               mesh->primitive == Primitive::TriangleStrip)) {
                return fail(error,
                    "GLES 3.0 feedback requires non-indexed points, lines or triangles: " +
                        pass.name);
            }
            has_custom_blend |= pass.blend >= BlendMode::Additive;
            if (pass.blend != BlendMode::None && !limits.float_blend &&
                std::ranges::any_of(pass.outputs, [&](const Ref &output) {
                    return output.kind == ResourceKind::Texture &&
                           pixel_format(spec.textures[output.index].format).type == GL_FLOAT;
                })) {
                return fail(error, "GLES 32-bit float target cannot blend: " + pass.name);
            }
            if (spec.window_lifecycle && !pass.blocks.empty() &&
                (!portable_window_blocks(pass.vertex, error) ||
                    !portable_window_blocks(pass.fragment, error))) {
                error = pass.name + ": " + error;
                return false;
            }
            if (!link(spec, pass, gpu, shader_cache, program_cache, owned_programs, error) ||
                !reflect_outputs(pass, gpu.program, requires_alpha, requires_final_alpha, error) ||
                !reflect_attributes(mesh, gpu.program, gpu, error) ||
                !reflect_feedback(spec, pass, mesh, gpu.program, limits, error) ||
                !reflect_uniforms(spec, pass, values, limits, gpu, error) ||
                !reflect_blocks(spec, pass, limits, gpu, error) ||
                !gl_ok(error, "preparing pass")) {
                error = pass.name + ": " + error;
                return false;
            }
            requires_physical_placement |=
                gpu.uniforms[PhysicalOrigin] >= 0 || gpu.uniforms[PhysicalSource] >= 0;
            for (std::size_t field = WindowBody; field <= DragVelocityValid; ++field)
                if (gpu.uniforms[field] >= 0)
                    window_input_demand |= window_input_bit(static_cast<Uniform>(field));
            sampler_count = std::max(sampler_count, gpu.sampler_count);
            block_count = std::max(block_count, gpu.block_count);
            max_outputs = std::max(max_outputs, static_cast<unsigned>(pass.outputs.size()));
            has_feedback |= pass.transform_feedback;
            for (unsigned unit = 0; unit < gpu.sampler_count; ++unit) {
                const auto ref = gpu.samplers[unit];
                if (ref.kind == ResourceKind::WorkspaceView) workspace_view_mask |= 1U << ref.index;
                if (ref.kind == ResourceKind::Texture && spec.textures[ref.index].image_depth)
                    gpu.volume_units |= std::uint32_t{1} << unit;
            }
            volume_units |= gpu.volume_units;
            uses_destination |=
                std::ranges::any_of(std::views::counted(gpu.samplers.begin(), gpu.sampler_count),
                    [](Ref ref) { return ref.kind == ResourceKind::Destination; });
            if (!pass.outputs.empty() && pass.outputs.front().kind == ResourceKind::Output) {
                final_is_last = i + 1 == spec.passes.size();
                const auto builtin = default_vertex();
                const bool fullscreen =
                    pass.mesh < 0 &&
                    (pass.vertex == builtin ||
                        (pass.vertex.size() == builtin.size() + 1 && pass.vertex.front() == '\n' &&
                            pass.vertex.ends_with(builtin)));
                // Source-over is associative. The first draw may replace
                // transparent storage only if it cannot overdraw itself;
                // subsequent draws must preserve the accumulated result.
                const bool sourceOver =
                    pass.blend == BlendMode::None || pass.blend == BlendMode::Premultiplied;
                final_source_over &=
                    final_draws == 0 ? sourceOver &&
                                           ((fullscreen && pass.iterations == 1) ||
                                               pass.blend != BlendMode::None) &&
                                           (!pass.clear || pass.iterations == 1)
                                     : sourceOver && pass.blend != BlendMode::None && !pass.clear;
                final_draws += pass.iterations;
                // Keep v1 gl_FragCoord relative to its private target.
                uses_frag_coord |= pass.fragment.find("gl_FragCoord") != std::string::npos;
                samples_borrowed_target |= gpu.sampler_count != 0;
                final_depth |= pass.depth_test != DepthTest::Disabled;
                blends_final |= pass.blend != BlendMode::None;
            } else if (final_draws != 0) {
                // Do not submit to the compositor until all private passes
                // that could fail have completed.
                final_source_over = false;
            }
            // Feedback executes with the already validated borrowed FBO bound.
            samples_borrowed_target |= pass.transform_feedback && gpu.sampler_count != 0;
        }
        if (spec.workspace_capture.profile != WorkspaceCaptureProfile::Legacy &&
            workspace_view_mask == 0)
            return fail(error, "workspace capture requires an active view sampler");
        if (!preflight_formats(error)) {
            return false;
        }
        if (!upload(error)) return false;
        const auto internal = [](ResourceKind kind) {
            return kind == ResourceKind::Texture || kind == ResourceKind::Buffer ||
                   kind == ResourceKind::Field || kind == ResourceKind::MeshIndices;
        };
        source_free = !spec.window_lifecycle &&
                      spec.workspace_capture.profile == WorkspaceCaptureProfile::Legacy &&
                      !spec.blur_mask && !spec.environment.used() &&
                      spec.environment.channel.empty() && spec.environment.settle_ms == 0 &&
                      std::ranges::all_of(spec.passes,
                          [&](const Pass &pass) {
                              return !package_detail::shader_pass_uses_borrowed_images(pass) &&
                                     std::ranges::all_of(pass.inputs, [&](const Binding &binding) {
                                         return internal(binding.resource.kind);
                                     });
                          }) &&
                      std::ranges::all_of(passes, [&](const CompiledPass &pass) {
                          return std::ranges::all_of(
                              std::views::counted(pass.samplers.begin(), pass.sampler_count),
                              [&](Ref ref) { return internal(ref.kind); });
                      });
        return true;
    }
    bool Program::Impl::preflight_formats(std::string &error) {
        if (!std::ranges::any_of(PACKAGE.passes, [](const Pass &pass) {
                return !pass.outputs.empty() && pass.outputs.front().kind == ResourceKind::Texture;
            })) {
            return true;
        }
        FormatProbe probe;
        for (const auto &pass : PACKAGE.passes) {
            if (!pass.outputs.empty() && pass.outputs.front().kind == ResourceKind::Texture &&
                !probe.check(PACKAGE, pass, stats, error)) {
                return false;
            }
        }
        return true;
    }
    bool Program::Impl::upload(std::string &error) {
        const bool hasVolumes = std::ranges::any_of(
            PACKAGE.textures, [](const Texture &texture) { return texture.image_depth != 0; });
        const UploadState pixels(hasVolumes);
        const auto arrayBuffer = integer(GL_ARRAY_BUFFER_BINDING);
        for (std::size_t i = 0; i < PACKAGE.meshes.size(); ++i) {
            const auto &indices = PACKAGE.meshes[i].indices;
            if (indices.empty()) {
                continue;
            }
            glGenBuffers(1, &elements[i]);
            if (!elements[i]) return fail(error, "cannot create mesh index buffer");
            // Upload through the generic array binding; attaching the EBO is VAO state.
            glBindBuffer(GL_ARRAY_BUFFER, elements[i]);
            const auto bytes = indices.size() * sizeof(indices.front());
            glBufferData(
                GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), indices.data(), GL_STATIC_DRAW);
            if (!gl_ok(error, "uploading mesh index buffer")) return false;
            count_storage(stats, bytes);
            stats.upload_bytes += bytes;
            immutable_asset_bytes += bytes;
        }
        glBindBuffer(GL_ARRAY_BUFFER, arrayBuffer);
        for (std::size_t i = 0; i < PACKAGE.textures.size(); ++i) {
            const auto &desc = PACKAGE.textures[i];
            if (desc.image.empty()) {
                continue;
            }
            const Extent size{desc.image_width, desc.image_height};
            if (desc.image_depth) {
                glGenTextures(1, &assets[i]);
                if (assets[i] == 0) return fail(error, "cannot create volume texture");
                glBindTexture(GL_TEXTURE_3D, assets[i]);
                glTexStorage3D(GL_TEXTURE_3D, 1, GL_R8, size.width, size.height, desc.image_depth);
                const GLint filter = desc.linear ? GL_LINEAR : GL_NEAREST;
                const GLint wrap = desc.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, filter);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, filter);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, wrap);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, wrap);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, wrap);
                if (!gl_ok(error, "allocating volume texture")) return false;
                glTexSubImage3D(GL_TEXTURE_3D,
                    0,
                    0,
                    0,
                    0,
                    size.width,
                    size.height,
                    desc.image_depth,
                    GL_RED,
                    GL_UNSIGNED_BYTE,
                    desc.image.data());
                if (!gl_ok(error, "uploading volume texture")) return false;
            } else {
                texture_storage(assets[i], desc, size);
                if (!gl_ok(error, "allocating texture")) return false;
                if (assets[i] == 0) return fail(error, "cannot create texture");
                const auto pixel = pixel_format(desc.format);
                glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    0,
                    0,
                    size.width,
                    size.height,
                    pixel.layout,
                    pixel.type,
                    desc.image.data());
                if (!gl_ok(error, "uploading texture")) return false;
            }
            count_storage(stats, desc.image.size());
            stats.upload_bytes += desc.image.size();
            immutable_asset_bytes += desc.image.size();
        }
        const bool sourceUsed = std::ranges::any_of(passes, [](const CompiledPass &pass) {
            return std::ranges::any_of(
                std::views::counted(pass.samplers.begin(), pass.sampler_count),
                [](Ref ref) { return linear_host_image(ref.kind); });
        });
        if (sourceUsed) {
            glGenSamplers(1, &source_sampler);
            if (source_sampler == 0) return fail(error, "cannot create source sampler");
            glSamplerParameteri(source_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glSamplerParameteri(source_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glSamplerParameteri(source_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glSamplerParameteri(source_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        if (PACKAGE.workspace_capture.scene == WorkspaceScene::ItemCards) {
            glGenSamplers(1, &workspace_mip_sampler);
            if (workspace_mip_sampler == 0)
                return fail(error, "cannot create workspace mip sampler");
            glSamplerParameteri(
                workspace_mip_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glSamplerParameteri(workspace_mip_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glSamplerParameteri(workspace_mip_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glSamplerParameteri(workspace_mip_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        return gl_ok(error, "uploading immutable shader resources");
    }
    Program::Program() = default;
    Program::~Program() = default;

    bool Program::initialize(Package package,
        const Values &values,
        std::string &error,
        GlResolver resolver,
        compute::GlResolver compute_resolver,
        compute::Backend backend,
        std::shared_ptr<void> compute_owner) {
        return initialize_profile(std::move(package),
            values,
            error,
            resolver,
            compute_resolver,
            backend,
            std::move(compute_owner),
            false);
    }

    bool Program::initialize_window(Package package,
        const Values &values,
        std::string &error,
        GlResolver resolver,
        compute::GlResolver compute_resolver,
        compute::Backend backend,
        std::shared_ptr<void> compute_owner) {
        return initialize_profile(std::move(package),
            values,
            error,
            resolver,
            compute_resolver,
            backend,
            std::move(compute_owner),
            true);
    }

    bool Program::initialize_profile(Package package,
        const Values &values,
        std::string &error,
        GlResolver resolver,
        compute::GlResolver compute_resolver,
        compute::Backend backend,
        std::shared_ptr<void> compute_owner,
        bool window) {
        if (package.window_lifecycle.has_value() != window)
            return fail(error,
                window ? "window lifecycle profile required"
                       : "window lifecycle profile requires initialize_window");
        if (const auto valid = validate_package(package); !valid) {
            return fail(error, valid.error());
        }
        // Offscreen/profile preparation is safe without a compositor adapter. Production
        // admission remains owned by the host bridge, which is not installed by default.
        if (const auto valid = validate_values(package, values); !valid) {
            return fail(error, valid.error());
        }
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        if (!version || !std::string_view(version).starts_with("OpenGL ES ")) {
            return fail(error, "native effects require a current GLES 3.0 context");
        }
        auto field_bindings = std::move(pending_field_bindings);
        pending_field_bindings.clear();
        // GL_MAJOR_VERSION itself is not a valid GLES 2.0 query.
        if (std::string_view(version).starts_with("OpenGL ES 2.")) {
            return Impl::prepare_gles2_raster(package,
                values,
                error,
                compute_resolver,
                std::move(compute_owner),
                m_impl,
                std::span<const std::pair<std::string, compute::SampledField>>{field_bindings});
        }
        if (integer(GL_MAJOR_VERSION) < 3) {
            return fail(error, "native effects require a current GLES 3.0 context");
        }
        if (!field_bindings.empty()) {
            return fail(error, "Program::bind_field is only supported on GLES 2.0 contexts");
        }
        if (!gl_ok(error, "entering program preparation")) {
            return false;
        }
        const auto previous = static_cast<GLuint>(integer(GL_CURRENT_PROGRAM));
        if (!can_use_program(previous, error)) {
            return false;
        }
        auto prepared =
            std::make_shared<Impl>(std::move(package), values, std::move(compute_owner));
        const bool ok = prepared->prepare(values, resolver, compute_resolver, backend, error);
        glUseProgram(previous);
        if (!ok) {
            (void)gl::clear_preexisting_gl_errors();
            return false;
        }
        if (!gl_ok(error, "restoring caller state after program preparation")) {
            return false;
        }
        m_impl = std::move(prepared);
        return true;
    }

    void Program::release() noexcept {
        pending_field_bindings.clear();
        m_impl.reset();
    }

    void Program::abandon() noexcept {
        pending_field_bindings.clear();
        if (m_impl) {
            m_impl->abandon_owner_resources();
            m_impl.reset();
        }
    }

    bool Program::bind_field(
        std::string_view name, const compute::SampledField &sampled, std::string &error) {
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        if (version && std::string_view(version).starts_with("OpenGL ES ") &&
            !std::string_view(version).starts_with("OpenGL ES 2.")) {
            return fail(error, "Program::bind_field is only supported on GLES 2.0 contexts");
        }
        pending_field_bindings.emplace_back(std::string{name}, sampled);
        return true;
    }

    const Package &Program::package() const {
        return m_impl->PACKAGE;
    }

    bool Program::can_composite_direct() const noexcept {
        return m_impl && m_impl->direct();
    }

    const Statistics &Program::statistics() const noexcept {
        return m_impl ? m_impl->stats : EMPTY_STATS;
    }
    compute::Statistics Program::compute_statistics() const noexcept {
        return m_impl && m_impl->compute_device ? m_impl->compute_device->statistics()
                                                : compute::Statistics{};
    }

    const compute::Capabilities *Program::compute_capabilities() const noexcept {
        return m_impl && m_impl->compute_device ? &m_impl->compute_device->capabilities() : nullptr;
    }
}  // namespace hyprimate::shader

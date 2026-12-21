#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

#include "PackageValidationPrivate.hpp"
#include "PackedFieldUniformNames.hpp"
#include "gl/GlslTokens.hpp"
#include "wasm/WasmRuntime.hpp"
#include "window/ContinuationBroker.hpp"

namespace hyprimate::shader::package_detail {
    [[noreturn]] void fail(const std::string &message) {
        if (!current_json_path) throw std::runtime_error(message);
        std::string path;
        current_json_path->append(path);
        throw std::runtime_error(message + " at " + path);
    }
    void require(bool condition, const std::string &message) {
        if (!condition) fail(message);
    }
    unsigned components(ValueType type) {
        switch (type) {
            case ValueType::Float:
            case ValueType::Int:
            case ValueType::Bool:
                return 1;
            case ValueType::Vec2:
                return 2;
            case ValueType::Vec3:
                return 3;
            case ValueType::Vec4:
                return 4;
        }
        fail("invalid parameter type");
    }
    void range(const Parameter &parameter, const Value &v) {
        require(v.type == parameter.initial.type && std::isfinite(parameter.minimum) &&
                    std::isfinite(parameter.maximum) && parameter.minimum <= parameter.maximum,
            "invalid parameter range/type: " + parameter.name);
        if (v.type == ValueType::Bool) {
            require(v.integer == 0 || v.integer == 1, "invalid boolean");
            return;
        }
        if (v.type == ValueType::Int) {
            require(static_cast<double>(v.integer) >= parameter.minimum &&
                        static_cast<double>(v.integer) <= parameter.maximum,
                "parameter outside range: " + parameter.name);
        } else
            for (unsigned i = 0; i < components(v.type); ++i)
                require(std::isfinite(v.numbers[i]) && v.numbers[i] >= parameter.minimum &&
                            v.numbers[i] <= parameter.maximum,
                    "parameter outside range: " + parameter.name);
    }
    unsigned pixel_bytes(Format f) {
        switch (f) {
            case Format::R8:
                return 1;
            case Format::RG8:
                return 2;
            case Format::RGBA8:
                return 4;
            case Format::R16F:
                return 2;
            case Format::RG16F:
                return 4;
            case Format::RGBA16F:
                return 8;
            case Format::R32F:
                return 4;
            case Format::RG32F:
                return 8;
            case Format::RGBA32F:
                return 16;
        }
        fail("invalid texture format");
    }
    namespace {
        bool identifier(std::string_view name) {
            if (name.empty() || name.starts_with("hypr_") || name.starts_with("gl_") ||
                name.find("__") != name.npos)
                return false;
            const auto alpha = [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
            };
            if (!alpha(name.front())) return false;
            for (char c : name)
                if (!alpha(c) && !(c >= '0' && c <= '9')) return false;
            // Includes ES 3.00 keywords and reserved future keywords, not merely C++ identifiers.
            static const std::unordered_set<std::string_view> reserved{"attribute",
                "const",
                "uniform",
                "varying",
                "layout",
                "centroid",
                "flat",
                "smooth",
                "break",
                "continue",
                "do",
                "for",
                "while",
                "switch",
                "case",
                "default",
                "if",
                "else",
                "subroutine",
                "in",
                "out",
                "inout",
                "float",
                "double",
                "int",
                "void",
                "bool",
                "true",
                "false",
                "invariant",
                "discard",
                "return",
                "mat2",
                "mat3",
                "mat4",
                "mat2x2",
                "mat2x3",
                "mat2x4",
                "mat3x2",
                "mat3x3",
                "mat3x4",
                "mat4x2",
                "mat4x3",
                "mat4x4",
                "vec2",
                "vec3",
                "vec4",
                "ivec2",
                "ivec3",
                "ivec4",
                "bvec2",
                "bvec3",
                "bvec4",
                "uint",
                "uvec2",
                "uvec3",
                "uvec4",
                "lowp",
                "mediump",
                "highp",
                "precision",
                "sampler2D",
                "sampler3D",
                "samplerCube",
                "sampler2DShadow",
                "samplerCubeShadow",
                "sampler2DArray",
                "sampler2DArrayShadow",
                "isampler2D",
                "isampler3D",
                "isamplerCube",
                "isampler2DArray",
                "usampler2D",
                "usampler3D",
                "usamplerCube",
                "usampler2DArray",
                "struct",
                "common",
                "partition",
                "active",
                "asm",
                "class",
                "union",
                "enum",
                "typedef",
                "template",
                "this",
                "resource",
                "goto",
                "inline",
                "noinline",
                "public",
                "static",
                "extern",
                "external",
                "interface",
                "long",
                "short",
                "half",
                "fixed",
                "unsigned",
                "superp",
                "input",
                "output",
                "hvec2",
                "hvec3",
                "hvec4",
                "dvec2",
                "dvec3",
                "dvec4",
                "fvec2",
                "fvec3",
                "fvec4",
                "sampler2DRect",
                "sampler3DRect",
                "sampler2DRectShadow",
                "sizeof",
                "cast",
                "namespace",
                "using",
                "row_major",
                "main",
                "texture",
                "textureLod",
                "textureSize",
                "texelFetch",
                "sin",
                "cos",
                "tan",
                "asin",
                "acos",
                "atan",
                "pow",
                "exp",
                "log",
                "sqrt",
                "abs",
                "sign",
                "floor",
                "ceil",
                "fract",
                "mod",
                "min",
                "max",
                "clamp",
                "mix",
                "step",
                "smoothstep",
                "length",
                "distance",
                "dot",
                "cross",
                "normalize",
                "reflect",
                "refract",
                "matrixCompMult",
                "lessThan",
                "greaterThan",
                "equal",
                "notEqual",
                "any",
                "all",
                "not",
                "dFdx",
                "dFdy",
                "fwidth"};
            static const std::unordered_set<std::string_view> builtins{"radians",
                "degrees",
                "sinh",
                "cosh",
                "tanh",
                "asinh",
                "acosh",
                "atanh",
                "exp2",
                "log2",
                "inversesqrt",
                "trunc",
                "round",
                "roundEven",
                "modf",
                "isnan",
                "isinf",
                "floatBitsToInt",
                "floatBitsToUint",
                "intBitsToFloat",
                "uintBitsToFloat",
                "packSnorm2x16",
                "unpackSnorm2x16",
                "packUnorm2x16",
                "unpackUnorm2x16",
                "packHalf2x16",
                "unpackHalf2x16",
                "faceforward",
                "outerProduct",
                "transpose",
                "determinant",
                "inverse",
                "lessThanEqual",
                "greaterThanEqual",
                "textureQueryLevels",
                "textureProj",
                "textureOffset",
                "texelFetchOffset",
                "textureProjOffset",
                "textureLodOffset",
                "textureProjLod",
                "textureProjLodOffset",
                "textureGrad",
                "textureGradOffset",
                "textureProjGrad",
                "textureProjGradOffset"};
            return !reserved.contains(name) && !builtins.contains(name);
        }
        void named(std::string_view name) {
            require(identifier(name), "invalid or reserved identifier: " + std::string(name));
        }
        void label(std::string_view name) {
            require(!name.empty() && name.find('\0') == name.npos, "empty or invalid name");
        }
        void resource_name(std::string_view name) {
            label(name);
            require(name != "source" && name != "output" && !name.ends_with(".read") &&
                        !name.ends_with(".write"),
                "reserved resource name or side suffix");
        }
        constexpr gl::Lexer::Options kShaderOptions{true, true};
        // Fully scan one stage (including any prepended helpers) so a lexer
        // error is reported with its stage and line even when the source
        // contains none of the identifiers, directives or uniforms the
        // targeted scans below look for; those scans stop at the error.
        // `source` is the assembled shader source for this stage: any configured
        // helpers are prepended before the authored body, so reported line
        // numbers count from the start of that assembled text.
        void require_lexically_valid(std::string_view source, std::string_view stage) {
            gl::Lexer lex(source, kShaderOptions);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
            }
            if (!lex.valid())
                fail(std::string(stage) + ": line " + std::to_string(lex.error_line()) + ": " +
                     std::string(lex.error_text()));
        }
        bool contains_legacy_image_tokens(std::string_view source) {
            constexpr std::array<std::string_view, 7> legacy{"hypr_source",
                "hypr_destination",
                "hypr_sample_source",
                "hypr_sample_destination",
                "hypr_lower_scene",
                "hypr_lower_scene_available",
                "hypr_lower_scene_uv"};
            gl::Lexer lex(source, kShaderOptions);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next())
                for (const auto name : legacy)
                    if (tok.equals(name)) return true;
            return false;
        }
        bool has_directive(std::string_view source, std::string_view name) {
            gl::Lexer lex(source, kShaderOptions);
            gl::Token previous{};
            bool have_previous = false;
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
                if (have_previous && previous.line_start && previous.text == "#" &&
                    tok.equals(name))
                    return true;
                previous = tok;
                have_previous = true;
            }
            return false;
        }
        bool only_splices(std::string_view gap) {
            while (!gap.empty()) {
                if (const auto n = gl::splice_length(gap); n)
                    gap.remove_prefix(n);
                else
                    return false;
            }
            return true;
        }
        bool contains_pasted_hash(std::string_view source) {
            gl::Lexer lex(source, kShaderOptions);
            gl::Token previous{};
            bool have_previous = false;
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
                if (have_previous && previous.text == "#" && tok.text == "#") {
                    const auto gap_begin = previous.text.data() + previous.text.size();
                    const auto gap_end = tok.text.data();
                    if (only_splices(std::string_view{
                            gap_begin, static_cast<std::size_t>(gap_end - gap_begin)}))
                        return true;
                }
                previous = tok;
                have_previous = true;
            }
            return false;
        }
        bool declaration_contains(std::string_view declaration, std::string_view name) {
            gl::Lexer lex(declaration, kShaderOptions);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next())
                if (tok.equals(name)) return true;
            return false;
        }
        template <typename Handler>
        void for_each_uniform_declaration(std::string_view source, Handler &&handler) {
            gl::Lexer lex(source, kShaderOptions);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
                if (!tok.equals("uniform")) continue;
                const char *begin = tok.text.data();
                const char *end = nullptr;
                bool brace = false;
                for (auto inner = lex.next(); !inner.empty(); inner = lex.next()) {
                    if (inner.text == "{") {
                        brace = true;
                        break;
                    }
                    if (inner.text == ";") {
                        end = inner.text.data() + inner.text.size();
                        break;
                    }
                }
                if (brace) continue;
                if (!end) break;
                handler(std::string_view{begin, static_cast<std::size_t>(end - begin)});
            }
            require(lex.valid(),
                "shader source: line " + std::to_string(lex.error_line()) + ": " +
                    std::string(lex.error_text()));
        }
        void forbid_parameter_uniforms(std::string_view source, const Package &package) {
            for_each_uniform_declaration(source, [&](std::string_view declaration) {
                for (const auto &parameter : package.parameters)
                    require(!declaration_contains(declaration, parameter.name),
                        "parameter uniform redeclared: " + parameter.name);
            });
        }
        void forbid_runtime_uniform(std::string_view source, std::string_view name) {
            for_each_uniform_declaration(source, [&](std::string_view declaration) {
                require(!declaration_contains(declaration, name),
                    "workspace view uniforms are declared by the runtime");
            });
        }
        void validate_stage(const Package &package, std::string_view source) {
            require(source.find('\0') == source.npos, "NUL in shader source");
            if (package.workspace_capture.profile != WorkspaceCaptureProfile::Legacy)
                require(!contains_legacy_image_tokens(source),
                    "workspace capture cannot use legacy source samplers");
            require(!has_directive(source, "version"), "shader bodies must omit #version");
            require(!has_directive(source, "extension"),
                "shader extensions are outside the native GLES 3.0 interface");
            // Uniform declarations may contain precision qualifiers and comma-separated names.
            forbid_parameter_uniforms(source, package);
        }
    }  // namespace
    bool shader_pass_uses_borrowed_images(const Pass &pass) {
        const auto image_tokens = [](std::string_view stage) {
            if (stage.empty()) return false;
            // A pasted token cannot be classified before shader preprocessing.
            return contains_pasted_hash(stage) || contains_legacy_image_tokens(stage);
        };
        return image_tokens(pass.vertex) || image_tokens(pass.fragment);
    }

    namespace {
        struct ValidationContext {
            const Package &package;
            std::set<Event> events;
            bool wallpaper = false;
            std::size_t ordinary_end = 0;
            std::size_t continuation_next = 0;
            std::size_t bytes = 0, decoded = 0, source_bytes = 0;
            std::set<std::string> names, parameters, mesh_names, pass_names;
            Phase phase = Phase::Initialize;
            bool presentation = false;
            bool workspace_view_used = false;
            std::set<std::pair<ResourceKind, unsigned>> produced;
            std::array<bool, MAX_MESHES> index_producers{};
            std::array<bool, MAX_MESHES> any_index_producer{};
            std::array<std::string_view, MAX_PASSES> cleared_depth{};
            unsigned cleared_depth_count = 0;
            explicit ValidationContext(const Package &p) : package(p) {
            }
        };
        bool has_first_owner_extent(const Package &p) {
            return std::ranges::any_of(
                p.textures, [](const Texture &texture) { return texture.first_owner_extent; });
        }
        bool has_original_wallpaper_continuation(const Package &p) {
            return std::ranges::any_of(p.continuations, [](const ContinuationDeclaration &decl) {
                return decl.wallpaper == ContinuationWallpaper::Original;
            });
        }
        bool original_only_environment(const Environment &env) {
            return env.original && !env.processed && !env.interactions && !env.publish &&
                   !env.sample_state && !env.settle_ms && env.channel.empty() && !env.state &&
                   !env.emit;
        }
        std::pair<bool, Lifetime> resource_info(const Package &p, Ref ref) {
            const auto &capture = p.workspace_capture;
            bool ping = false;
            Lifetime life = Lifetime::Persistent;
            switch (ref.kind) {
                case ResourceKind::Texture:
                    require(ref.index < p.textures.size(), "invalid texture ref");
                    ping = p.textures[ref.index].ping_pong;
                    life = p.textures[ref.index].lifetime;
                    break;
                case ResourceKind::Field:
                    require(ref.index < p.fields.size(), "invalid field ref");
                    ping = p.fields[ref.index].ping_pong;
                    life = p.fields[ref.index].lifetime;
                    break;
                case ResourceKind::Buffer:
                    require(ref.index < p.buffers.size(), "invalid buffer ref");
                    ping = p.buffers[ref.index].ping_pong;
                    life = p.buffers[ref.index].lifetime;
                    break;
                case ResourceKind::MeshIndices:
                    require(ref.index < p.meshes.size() && p.meshes[ref.index].index_stream,
                        "invalid mesh index stream ref");
                    break;
                case ResourceKind::Source:
                case ResourceKind::Output:
                    require(ref.index == 0, "invalid host ref");
                    break;
                case ResourceKind::WorkspaceView: {
                    require(workspace_view_allowed(capture.profile, ref.index),
                        "workspace view does not match capture profile");
                    break;
                }
                case ResourceKind::WorkspaceItem:
                    require(capture.scene == WorkspaceScene::ItemCards && ref.index < 4,
                        "invalid workspace item ref");
                    break;
                default:
                    fail("invalid resource kind");
            }
            require(ping ? (ref.side == Side::Read || ref.side == Side::Write)
                         : ref.side == Side::Single,
                "resource side does not match ping_pong declaration");
            return {ping, life};
        }
        void validate_events(ValidationContext &context) {
            const auto &p = context.package;
            auto &events = context.events;
            {
                PathGuard events_guard("events");
                require(!p.events.empty() && p.events.size() <= 6, "invalid events");
                for (std::size_t i = 0; i < p.events.size(); ++i) {
                    IndexGuard event_guard(i);
                    require(p.events[i] >= Event::Open && p.events[i] <= Event::Wallpaper &&
                                events.insert(p.events[i]).second,
                        "invalid or duplicate event");
                }
            }
            if (p.event_capabilities) {
                PathGuard capabilities_guard("event_capabilities");
                {
                    PathGuard version_guard("version");
                    require(p.event_capabilities->version == 1,
                        "unsupported event capabilities version");
                }
                const auto event_name = [](Event event) {
                    switch (event) {
                        case Event::Open:
                            return std::string_view{"open"};
                        case Event::Close:
                            return std::string_view{"close"};
                        case Event::Move:
                            return std::string_view{"move"};
                        case Event::Resize:
                            return std::string_view{"resize"};
                        case Event::Workspace:
                            return std::string_view{"workspace"};
                        case Event::Wallpaper:
                            return std::string_view{"wallpaper"};
                    }
                    return std::string_view{"unknown"};
                };
                std::set<Event> declared;
                for (const auto &declaration : p.event_capabilities->events) {
                    PathGuard declaration_guard(event_name(declaration.event));
                    require(events.contains(declaration.event) &&
                                declared.insert(declaration.event).second,
                        "event capability declaration requires a unique supported event");
                    std::set<EventCapability> capabilities;
                    const auto validate_list = [&](const auto &list,
                                                   bool optional,
                                                   std::string_view list_name) {
                        PathGuard list_guard(list_name);
                        for (std::size_t capability_index = 0; capability_index < list.size();
                            ++capability_index) {
                            IndexGuard capability_guard(capability_index);
                            const auto capability = list[capability_index];
                            require(
                                ((declaration.event == Event::Close &&
                                     capability == EventCapability::RetainedCloseRecenter) ||
                                    (declaration.event == Event::Close &&
                                        capability == EventCapability::PosedCloseBlur &&
                                        p.version == 2 && p.window_lifecycle &&
                                        !p.window_lifecycle->worker_version && p.blur_mask &&
                                        p.window_lifecycle->close_placement ==
                                            WindowClosePlacement::Fixed &&
                                        p.window_lifecycle->close_blur.value_or(
                                            WindowCloseBlur::Posed) == WindowCloseBlur::Posed &&
                                        !p.requests_retained_close_recenter()) ||
                                    (optional && capability == EventCapability::LiveLowerScene &&
                                        (declaration.event == Event::Open ||
                                            declaration.event == Event::Move) &&
                                        p.version == 2 && p.window_lifecycle &&
                                        !p.window_lifecycle->worker_version)) &&
                                    capabilities.insert(capability).second,
                                "unsupported or duplicate event capability");
                        }
                    };
                    validate_list(declaration.required, false, "required");
                    validate_list(declaration.optional, true, "optional");
                }
                require(!p.requests_retained_close_recenter() || !p.window_lifecycle ||
                            p.window_lifecycle->close_placement != WindowClosePlacement::Recenter,
                    "retained close recenter conflicts with legacy close placement");
            }
        }
        void validate_capture_environment(ValidationContext &context) {
            const auto &p = context.package;
            auto &events = context.events;
            const auto &env = p.environment;
            const auto &capture = p.workspace_capture;
            {
                PathGuard capture_guard("workspace_capture");
                require(capture.profile >= WorkspaceCaptureProfile::Legacy &&
                            capture.profile <= WorkspaceCaptureProfile::SceneStack &&
                            capture.timing >= WorkspaceCaptureTiming::Configured &&
                            capture.timing <= WorkspaceCaptureTiming::Native,
                    "invalid workspace capture options");
                {
                    PathGuard boundary_guard("live_boundary");
                    require(capture.profile == WorkspaceCaptureProfile::SceneStack
                                ? std::isfinite(capture.live_boundary) &&
                                      capture.live_boundary >= 0 && capture.live_boundary <= 1
                                : capture.live_boundary == 1,
                        "live_boundary requires a scene_stack number in [0,1]");
                }
                {
                    PathGuard layers_guard("live_layers");
                    require(!capture.live_layers ||
                                capture.profile == WorkspaceCaptureProfile::SceneStack,
                        "live_layers requires scene_stack");
                }
                {
                    PathGuard scene_guard("scene");
                    require(capture.scene == WorkspaceScene::None ||
                                (capture.scene == WorkspaceScene::ItemCards &&
                                    capture.profile == WorkspaceCaptureProfile::SceneStack),
                        "workspace scene requires scene_stack");
                }
            }
            if (capture.profile != WorkspaceCaptureProfile::Legacy) {
                require(p.version == 2 && events.size() == 1 && events.contains(Event::Workspace) &&
                            !env.used() && env.channel.empty() && env.settle_ms == 0 &&
                            !p.blur_mask &&
                            std::ranges::all_of(p.bounds, [](float b) { return b == 0; }),
                    "workspace capture requires a workspace-only v2 package without legacy capture "
                    "options");
            } else {
                require(capture.timing == WorkspaceCaptureTiming::Configured,
                    "workspace capture options require a profile");
            }
            context.wallpaper = events.contains(Event::Wallpaper);
            const bool wallpaper = context.wallpaper;
            if (env.used() || !env.channel.empty() || env.settle_ms) {
                PathGuard environment_guard("environment");
                require(!events.contains(Event::Workspace) && (!wallpaper || events.size() == 1),
                    "environment resources require a window or a wallpaper-only package");
                require((!env.interactions && !env.publish && !env.state && env.settle_ms == 0) ||
                            wallpaper,
                    "environment publishing and interactions require a wallpaper package");
                require(!wallpaper || (!env.sample_state && !env.processed && !env.emit),
                    "wallpaper cannot sample its own output or emit to itself");
                require(env.settle_ms <= 60000 && (!env.interactions || env.settle_ms > 0),
                    "reactive wallpaper requires a bounded positive settle_ms");
                require(!env.settle_ms || env.interactions, "settle_ms requires interactions");
                require(!(env.state || env.emit || env.sample_state) || !env.channel.empty(),
                    "environment state and emissions require a channel");
                if (!env.channel.empty()) {
                    PathGuard channel_guard("channel");
                    named(env.channel);
                    require(env.channel.size() <= 64 &&
                                (env.interactions || env.state || env.emit || env.sample_state),
                        "invalid or unused environment channel");
                }
            }
            {
                PathGuard bounds_guard("bounds");
                for (std::size_t i = 0; i < p.bounds.size(); ++i) {
                    IndexGuard bound_guard(i);
                    require(std::isfinite(p.bounds[i]) && p.bounds[i] >= 0 && p.bounds[i] <= 2,
                        "bounds must be in [0,2]");
                }
            }
            {
                PathGuard version_guard("version");
                require(p.version == SPEC_VERSION || p.version == 2, "unsupported package version");
            }
            {
                PathGuard wasm_guard("wasm");
                require(p.wasm.size() <= wasm::MaxModuleBytes, "WASM module exceeds 512 KiB");
                if (!p.wasm.empty()) require(p.version == 2, "WASM requires manifest version 2");
            }
            using animation::ContinuationBroker;
            using animation::RecordLaneKind;
            {
                PathGuard continuations_guard("continuations");
                require(p.continuations.size() <= ContinuationBroker::MAX_DECLARATIONS,
                    "too many continuation declarations");
            }
            context.ordinary_end =
                p.continuations.empty() ? p.passes.size() : p.continuations.front().begin;
            const auto &ordinary_end = context.ordinary_end;
            {
                PathGuard continuations_guard("continuations");
                require(p.continuations.empty() ||
                            (p.version == 2 && p.window_lifecycle && !p.wasm.empty() &&
                                (!p.window_lifecycle->worker_version ||
                                    p.window_lifecycle->worker_version == 3) &&
                                ordinary_end > 0 && ordinary_end <= p.passes.size()),
                    "continuations require a window lifecycle, WASM and v3 when using a worker");
            }
        }
        void validate_continuations(ValidationContext &context) {
            const auto &p = context.package;
            const auto &env = p.environment;
            const auto &ordinary_end = context.ordinary_end;
            auto &next = context.continuation_next;
            using animation::ContinuationBroker;
            using animation::RecordLaneKind;
            std::set<std::string> continuation_ids;
            next = ordinary_end;
            PathGuard continuations_guard("continuations");
            std::size_t declaration_index = 0;
            for (const auto &decl : p.continuations) {
                IndexGuard declaration_guard(declaration_index++);
                label(decl.id);
                require(decl.version == 1 && continuation_ids.insert(decl.id).second &&
                            (decl.ingress == animation::PublicationKind::AcceptedOwnerDraw ||
                                decl.ingress ==
                                    animation::PublicationKind::ApprovedPrepaintObservation),
                    "invalid continuation version, id or ingress");
                require(
                    !decl.observation_scope ||
                        (*decl.observation_scope == ContinuationObservationScope::CurrentOutput &&
                            decl.ingress ==
                                animation::PublicationKind::ApprovedPrepaintObservation),
                    "observation scope requires approved prepaint ingress");
                const auto &l = decl.limits;
                require(
                    l.stride && l.stride % 4 == 0 && l.stride / 4 == decl.lanes.size() &&
                        !decl.lanes.empty() && decl.lanes.size() <= ContinuationBroker::MAX_LANES &&
                        l.packet_records &&
                        l.packet_records <= ContinuationBroker::MAX_PACKET_RECORDS &&
                        l.tick_records >= l.packet_records &&
                        l.tick_records <= ContinuationBroker::MAX_TICK_RECORDS &&
                        l.packet_bytes <= ContinuationBroker::MAX_PACKET_BYTES &&
                        l.tick_bytes <= ContinuationBroker::MAX_TICK_BYTES &&
                        std::size_t(l.stride) * l.packet_records <= l.packet_bytes &&
                        std::size_t(l.stride) * l.tick_records <= l.tick_bytes && decl.max_draws &&
                        decl.max_draws <= ContinuationBroker::MAX_PACKET_RECORDS,
                    "invalid continuation record or tick limits");
                std::array<bool, ContinuationBroker::MAX_LANES> seen{};
                for (std::size_t lane_index = 0; lane_index < decl.lanes.size(); ++lane_index) {
                    PathGuard lanes_guard("lanes");
                    const auto &lane = decl.lanes[lane_index];
                    IndexGuard lane_guard(lane_index);
                    require(lane.offset % 4 == 0 && lane.offset / 4 < decl.lanes.size() &&
                                !seen[lane.offset / 4] && lane.kind >= RecordLaneKind::F32 &&
                                lane.kind <= RecordLaneKind::Zero,
                        "invalid or overlapping continuation lane");
                    seen[lane.offset / 4] = true;
                    require((lane.constrained || (lane.minimum == 0 && lane.maximum == 0)) &&
                                (!lane.constrained ||
                                    ((lane.kind == RecordLaneKind::I32 ||
                                         lane.kind == RecordLaneKind::U32) &&
                                        lane.minimum <= lane.maximum &&
                                        lane.minimum >=
                                            (lane.kind == RecordLaneKind::I32 ? INT32_MIN : 0) &&
                                        lane.maximum <= (lane.kind == RecordLaneKind::I32
                                                                ? INT32_MAX
                                                                : INT64_C(4294967295)))),
                        "invalid continuation lane bounds");
                }
                require(decl.begin == next && decl.begin < decl.end && decl.end <= p.passes.size(),
                    "continuation pass groups must be disjoint contiguous suffixes");
                next = decl.end;
                bool initialize = false, update = false, render = false;
                for (std::size_t i = decl.begin; i < decl.end; ++i) {
                    IndexGuard pass_guard(i, RootPath{});
                    const auto &pass = p.passes[i];
                    initialize |= pass.phase == Phase::Initialize;
                    update |= pass.phase == Phase::Update && !pass.cpu.empty();
                    render |= pass.phase == Phase::Render;
                    require(!shader_pass_uses_borrowed_images(pass) &&
                                std::ranges::none_of(pass.inputs,
                                    [](const Binding &binding) {
                                        return binding.resource.kind != ResourceKind::Texture &&
                                               binding.resource.kind != ResourceKind::Field;
                                    }) &&
                                pass.workspace_items == WorkspaceItems::None,
                        "continuation pass cannot access borrowed images");
                }
                require(initialize && update && render,
                    "continuation requires initialize, CPU update and render");
                std::uint64_t placements = 0;
                std::size_t render_begin = decl.begin;
                while (render_begin < decl.end && p.passes[render_begin].phase != Phase::Render)
                    ++render_begin;
                std::size_t slice_next = render_begin;
                require(
                    !decl.slices.empty() && decl.slices.size() <= 3, "invalid continuation slices");
                std::size_t slice_index = 0;
                for (const auto &slice : decl.slices) {
                    PathGuard slices_guard("slices");
                    IndexGuard slice_guard(slice_index++);
                    std::uint64_t bit = 0;
                    {
                        PathGuard placement_guard("placement");
                        require(slice.placement >= ContinuationPlacement::PostWallpaper &&
                                    slice.placement <= ContinuationPlacement::PostWindows &&
                                    slice.begin == slice_next && slice.begin < slice.end &&
                                    slice.end <= decl.end,
                            "invalid continuation placement slice");
                        bit = std::uint64_t{1} << static_cast<unsigned>(slice.placement);
                        require(!(placements & bit), "duplicate continuation placement");
                    }
                    placements |= bit;
                    for (auto i = slice.begin; i < slice.end; ++i) {
                        IndexGuard slice_pass_guard(i, RootPath{});
                        require(p.passes[i].phase == Phase::Render,
                            "placement contains non-render pass");
                    }
                    require(std::ranges::any_of(
                                std::span(p.passes).subspan(slice.begin, slice.end - slice.begin),
                                [](const Pass &pass) {
                                    return std::ranges::any_of(pass.outputs,
                                        [](Ref ref) { return ref.kind == ResourceKind::Output; });
                                }),
                        "placement must write output");
                    slice_next = slice.end;
                }
                require(slice_next == decl.end && placements == l.placements,
                    "continuation placement mask or coverage mismatch");
                require(!decl.observation_scope ||
                            (decl.wallpaper == ContinuationWallpaper::Original
                                    ? placements == (std::uint64_t{1} << static_cast<unsigned>(
                                                         ContinuationPlacement::PostWallpaper))
                                    : placements == (std::uint64_t{1} << static_cast<unsigned>(
                                                         ContinuationPlacement::PostWindows))),
                    "current-output observation requires its declared placement only");
                if (decl.wallpaper == ContinuationWallpaper::Original)
                    require(
                        env.original &&
                            decl.observation_scope == ContinuationObservationScope::CurrentOutput &&
                            placements == (std::uint64_t{1} << static_cast<unsigned>(
                                               ContinuationPlacement::PostWallpaper)),
                        "original wallpaper sampling requires environment.original, current_output "
                        "and "
                        "post_wallpaper only");
            }
            if (p.window_lifecycle && env.used())
                require(original_only_environment(env) && has_original_wallpaper_continuation(p),
                    "window lifecycle environment access requires original wallpaper continuation "
                    "capability only");
        }
        void validate_gpu_update_extents(ValidationContext &context) {
            const auto &p = context.package;
            const auto &ordinary_end = context.ordinary_end;
            const auto &next = context.continuation_next;
            require(next == p.passes.size(), "unclaimed continuation passes");
            const bool has_cpu =
                std::ranges::any_of(p.passes, [](const Pass &pass) { return !pass.cpu.empty(); });
            require(p.wasm.empty() || has_cpu, "WASM module requires a CPU pass");
            const bool has_first_owner = has_first_owner_extent(p);
            if (p.window_lifecycle) {
                const auto &profile = *p.window_lifecycle;
                require(ordinary_end >= (profile.worker_version ? 2U : 4U),
                    "window_lifecycle requires project and render passes");
                if (profile.gpu_update) {
                    PathGuard lifecycle_guard("window_lifecycle");
                    PathGuard gpu_guard("gpu_update");
                    const auto &options = *profile.gpu_update;
                    require(options.extent_parameters || options.run_parameter,
                        "gpu_update requires extent_parameters or run_parameter");
                    if (options.extent_parameters) {
                        PathGuard extent_guard("extent_parameters");
                        const auto [width_index, height_index] = *options.extent_parameters;
                        require(width_index < p.parameters.size() &&
                                    height_index < p.parameters.size() &&
                                    width_index != height_index,
                            "gpu_update extent parameters must be distinct declared parameters");
                        const std::array<unsigned, 2> extent{width_index, height_index};
                        for (std::size_t extent_position = 0; extent_position < extent.size();
                            ++extent_position) {
                            const auto index = extent[extent_position];
                            IndexGuard extent_item_guard(extent_position);
                            const auto &parameter = p.parameters[index];
                            require(parameter.initial.type == ValueType::Int &&
                                        parameter.minimum >= 1 &&
                                        parameter.maximum >= parameter.minimum &&
                                        std::isfinite(parameter.maximum) &&
                                        std::floor(parameter.minimum) == parameter.minimum &&
                                        std::floor(parameter.maximum) == parameter.maximum &&
                                        parameter.maximum <= compute::MAX_EXTENT,
                                "gpu_update extent parameters require bounded positive integer "
                                "ranges");
                            {
                                IndexGuard project_guard(profile.project_pass(), RootPath{});
                                PathGuard project_parameters_guard("parameters");
                                require(
                                    std::ranges::find(
                                        p.passes[profile.project_pass()].cpu_parameters, index) !=
                                        p.passes[profile.project_pass()].cpu_parameters.end(),
                                    "Project must write both gpu_update extent parameters");
                            }
                        }
                    }
                    if (options.run_parameter) {
                        PathGuard run_guard("run_parameter");
                        require(*options.run_parameter < p.parameters.size() &&
                                    p.parameters[*options.run_parameter].initial.type ==
                                        ValueType::Bool,
                            "gpu_update run_parameter must be a declared bool");
                        {
                            IndexGuard project_guard(profile.project_pass(), RootPath{});
                            PathGuard project_parameters_guard("parameters");
                            require(
                                std::ranges::find(p.passes[profile.project_pass()].cpu_parameters,
                                    *options.run_parameter) !=
                                    p.passes[profile.project_pass()].cpu_parameters.end(),
                                "Project must write gpu_update run_parameter");
                        }
                    }
                }
                {
                    PathGuard lifecycle_guard("window_lifecycle");
                    PathGuard gpu_guard("gpu_update");
                    require(has_first_owner ==
                                bool(profile.gpu_update && profile.gpu_update->extent_parameters),
                        "first_owner textures require exactly one gpu_update extent group");
                }
            }
            require(p.window_lifecycle || !has_first_owner,
                "first_owner textures require gpu_update extent parameters");
        }
        void validate_window_lifecycle_profile(ValidationContext &context) {
            const auto &p = context.package;
            const auto &env = p.environment;
            const auto &capture = p.workspace_capture;
            auto &events = context.events;
            const auto &ordinary_end = context.ordinary_end;
            {
                PathGuard timing_guard("timing");
                require(p.window_timing == WindowTiming::Fixed ||
                            p.window_timing == WindowTiming::Natural,
                    "invalid window timing");
                if (p.window_timing == WindowTiming::Natural) {
                    const bool synchronous =
                        p.version == 2 && !p.wasm.empty() && p.window_lifecycle &&
                        p.window_lifecycle->version == 1 && !p.window_lifecycle->worker_version;
                    require(p.window_timing != WindowTiming::Natural || synchronous,
                        "natural timing requires a synchronous v1 window lifecycle");
                }
            }
            if (p.live_parameter_mask) {
                PathGuard mutable_guard("mutable_parameters");
                const bool synchronous = p.version == 2 && !p.wasm.empty() && p.window_lifecycle &&
                                         p.window_lifecycle->version == 1 &&
                                         !p.window_lifecycle->worker_version;
                require(!p.live_parameter_mask || synchronous,
                    "mutable parameters require a synchronous v1 window lifecycle");
            }
            if (p.window_lifecycle) {
                const auto &profile = *p.window_lifecycle;
                PathGuard lifecycle_guard("window_lifecycle");
                require(p.version == 2 && profile.version == 1 && !p.wasm.empty() &&
                            (!profile.worker_version ||
                                (*profile.worker_version >= 1 && *profile.worker_version <= 3)),
                    "window_lifecycle requires manifest v2, profile v1 and WASM");
                if (profile.capture_projection) {
                    PathGuard capture_guard("capture_projection");
                    require(!profile.worker_version && !profile.worker_normalized &&
                                !profile.continue_open_to_close && p.continuations.empty(),
                        "capture projection requires a synchronous lifecycle without "
                        "continuations");
                    require(std::ranges::none_of(p.passes,
                                [](const Pass &pass) {
                                    return !pass.cpu.empty() && !pass.outputs.empty();
                                }),
                        "capture projection does not support CPU resource outputs");
                    label(profile.capture_projection->project);
                }
                require(!profile.fuel_per_quantum ||
                            (*profile.fuel_per_quantum >= 1 &&
                                *profile.fuel_per_quantum <= MAX_FUEL_PER_QUANTUM),
                    "window fuel_per_quantum must be between 1 and 128000000");
                require(profile.motion_trigger == WindowMotionTrigger::Selected ||
                            profile.motion_trigger == WindowMotionTrigger::Translation,
                    "invalid window motion trigger");
                require(profile.close_placement == WindowClosePlacement::Fixed ||
                            profile.close_placement == WindowClosePlacement::Recenter,
                    "invalid window close placement");
                require((!(profile.drive_body || profile.settle_open_fade) ||
                            events.contains(Event::Open)) &&
                            (profile.close_placement == WindowClosePlacement::Fixed ||
                                events.contains(Event::Close)) &&
                            (!profile.open_edge || events.contains(Event::Open)) &&
                            (!profile.close_edge || events.contains(Event::Close)),
                    "window_lifecycle option requires its event");
                const auto valid_edge = [&](const WindowEdgeFrame &edge, bool close) {
                    if ((edge.bounds != WindowEdgeBounds::Screen &&
                            edge.bounds != WindowEdgeBounds::WorkArea) ||
                        (edge.fallback && (*edge.fallback < WindowEdge::Top ||
                                              *edge.fallback > WindowEdge::Right)) ||
                        (!edge.fallback && !edge.preferred_parameter && !edge.fallback_parameter) ||
                        (close ? edge.side < WindowCloseSide::Auto ||
                                     edge.side > WindowCloseSide::Right
                               : edge.side != WindowCloseSide::Auto))
                        return false;
                    const auto valid_parameter =
                        [&](std::optional<unsigned> index, int min, int max) {
                            if (!index) return true;
                            if (*index >= p.parameters.size()) return false;
                            const auto &parameter = p.parameters[*index];
                            return parameter.initial.type == ValueType::Int &&
                                   parameter.minimum >= min && parameter.maximum <= max &&
                                   parameter.minimum <= parameter.maximum &&
                                   std::floor(parameter.minimum) == parameter.minimum &&
                                   std::floor(parameter.maximum) == parameter.maximum;
                        };
                    return (!edge.preferred_parameter ||
                               (edge.side == WindowCloseSide::Auto && !edge.bounds_parameter &&
                                   !edge.fallback_parameter && !edge.side_parameter)) &&
                           (close || !edge.side_parameter) &&
                           valid_parameter(edge.preferred_parameter, -1, 4) &&
                           valid_parameter(edge.bounds_parameter, 0, 1) &&
                           valid_parameter(edge.fallback_parameter, 0, 3) &&
                           valid_parameter(edge.side_parameter, 0, 6);
                };
                {
                    PathGuard edge_guard("edge_frame");
                    if (profile.open_edge) {
                        PathGuard open_guard("open");
                        require(valid_edge(*profile.open_edge, false), "invalid window edge frame");
                    }
                    if (profile.close_edge) {
                        PathGuard close_guard("close");
                        require(valid_edge(*profile.close_edge, true), "invalid window edge frame");
                    }
                }
                require(events.size() <= 4 && !events.contains(Event::Workspace) &&
                            !events.contains(Event::Wallpaper) &&
                            (!env.used() || (original_only_environment(env) &&
                                                has_original_wallpaper_continuation(p))) &&
                            env.channel.empty() && env.settle_ms == 0 &&
                            capture.profile == WorkspaceCaptureProfile::Legacy &&
                            std::ranges::all_of(p.bounds, [](float b) { return b == 0; }),
                    "window_lifecycle cannot combine with workspace, environment or legacy bounds");
                require(
                    !profile.blur_source ||
                        (p.blur_mask && (*profile.blur_source == WindowBlurSource::Shape ||
                                            *profile.blur_source == WindowBlurSource::WindowAlpha)),
                    "window_lifecycle blur_source requires a declared blur mask");
                require(!profile.mapped_blur.value_or(false) ||
                            profile.blur_source.value_or(WindowBlurSource::Shape) ==
                                WindowBlurSource::Shape,
                    "mapped_blur requires the native shape source");
                require(!profile.close_blur ||
                            (p.blur_mask && events.contains(Event::Close) &&
                                (*profile.close_blur == WindowCloseBlur::Posed ||
                                    *profile.close_blur == WindowCloseBlur::NativeUnwarped)),
                    "window_lifecycle close_blur requires a declared close event and blur mask");
                require(!profile.handoff_bytes ||
                            (*profile.handoff_bytes <= wasm::WorkerMaxHandoffBytes &&
                                *profile.handoff_bytes > 0 &&
                                (!profile.worker_version || profile.worker_version == 3) &&
                                (events.contains(Event::Move) || events.contains(Event::Resize) ||
                                    events.contains(Event::Close))),
                    "handoff_bytes requires a bounded motion or close handoff and worker v3");
                require(!profile.continue_open_to_close ||
                            (profile.worker_version == 3 && events.size() == 2 &&
                                events.contains(Event::Open) && events.contains(Event::Close)),
                    "Open continuation requires a v3 Open and Close worker");
                require(!profile.worker_obstacles || profile.worker_version == 3,
                    "worker obstacles require worker v3");
                require(
                    !profile.presentation_checkpoints ||
                        (profile.worker_version == 3 && *profile.presentation_checkpoints >= 3 &&
                            *profile.presentation_checkpoints <= 8),
                    "presentation_checkpoints requires worker v3 and a capacity between 3 and 8");
                require(!profile.output_layout ||
                            (!profile.worker_version &&
                                (events.contains(Event::Move) || events.contains(Event::Resize))),
                    "output_layout requires synchronous Move or Resize lifecycle");
                if (profile.worker_version) {
                    PathGuard worker_guard("worker");
                    const bool v3 = *profile.worker_version == 3;
                    const bool normalized = profile.normalized_worker();
                    const bool open = !normalized && events.contains(Event::Open);
                    const bool valid_v3_events =
                        v3 &&
                        ((events.size() == 1 &&
                             (events.contains(Event::Move) || events.contains(Event::Resize) ||
                                 events.contains(Event::Close))) ||
                            (profile.continue_open_to_close && events.size() == 2 &&
                                events.contains(Event::Open) && events.contains(Event::Close)));
                    require(
                        (valid_v3_events ||
                            (!v3 && events.size() == 1 &&
                                (open ? profile.motion_trigger == WindowMotionTrigger::Selected
                                      : events.contains(normalized ? Event::Resize : Event::Move) &&
                                            !profile.drive_body && !profile.settle_open_fade))) &&
                            profile.close_placement == WindowClosePlacement::Fixed &&
                            (v3 || (!profile.open_edge && !profile.close_edge)) &&
                            !profile.edge_sides && !profile.gpu_update && p.fields.empty(),
                        "unsupported worker lifecycle event combination or legacy features");
                    require(!profile.worker_normalized || (v3 && events.size() == 1 &&
                                                              (events.contains(Event::Move) ||
                                                                  events.contains(Event::Resize))),
                        "normalized v3 worker requires a single motion event");
                    if (profile.worker_normalized) {
                        require(
                            ordinary_end == 2 && p.passes[1].mesh >= 0 &&
                                static_cast<std::size_t>(p.passes[1].mesh) < p.meshes.size() &&
                                p.meshes[static_cast<std::size_t>(p.passes[1].mesh)].index_stream,
                            "normalized v3 worker requires an indexed mesh");
                    }
                    if (normalized) {
                        require(profile.motion_trigger == WindowMotionTrigger::Translation &&
                                    p.textures.empty() && ordinary_end == 2 &&
                                    p.passes[1].phase == Phase::Render && p.passes[1].mesh >= 0 &&
                                    p.passes[1].clear && p.passes[1].blend == BlendMode::None &&
                                    !p.passes[1].depth_attachment &&
                                    p.passes[1].depth_test == DepthTest::Disabled &&
                                    p.passes[1].inputs.empty() && p.passes[1].outputs.size() == 1 &&
                                    p.passes[1].outputs[0].kind == ResourceKind::Output,
                            "normalized worker requires one clear-first private final mesh pass");
                    }
                    require(
                        !profile.worker_fuel_per_quantum ||
                            (*profile.worker_fuel_per_quantum >= 1 &&
                                *profile.worker_fuel_per_quantum <= MAX_WORKER_FUEL_PER_QUANTUM),
                        "worker fuel_per_quantum must be between 1 and 128000000");
                } else {
                    require(!profile.worker_normalized, "normalized requires a v3 worker");
                    require(!profile.worker_fuel_per_quantum,
                        "worker fuel_per_quantum requires a worker lifecycle");
                }
                require(
                    std::ranges::all_of(p.buffers,
                        [](const Buffer &buffer) {
                            return buffer.lifetime == Lifetime::Persistent && !buffer.ping_pong;
                        }) &&
                        std::ranges::none_of(p.meshes,
                            [&](const Mesh &mesh) {
                                return (!profile.worker_version && mesh.index_stream.has_value()) ||
                                       (mesh.drawCountParameter >= 0 && mesh.indices.empty() &&
                                           (mesh.primitive != Primitive::Triangles ||
                                               mesh.count % 3 != 0));
                            }),
                    "window_lifecycle requires persistent single-side buffers and immutable "
                    "non-worker "
                    "mesh indices");
                require(
                    std::ranges::all_of(p.fields,
                        [](const Field &field) { return field.lifetime == Lifetime::Persistent; }),
                    "window_lifecycle requires persistent fields");
            }
        }
        void validate_counts_and_parameters(ValidationContext &context) {
            const auto &p = context.package;
            auto &parameters = context.parameters;
            require(p.parameters.size() <= MAX_PARAMETERS && p.textures.size() <= MAX_TEXTURES &&
                        p.fields.size() + p.textures.size() <= MAX_TEXTURES &&
                        p.buffers.size() <= MAX_BUFFERS && p.meshes.size() <= MAX_MESHES &&
                        !p.passes.empty() && p.passes.size() <= MAX_PASSES,
                "package count limit exceeded");
            {
                PathGuard mutable_guard("mutable_parameters");
                require(p.parameters.size() == 64 ||
                            (p.live_parameter_mask >> p.parameters.size()) == 0,
                    "mutable parameter mask exceeds declared parameters");
            }
            {
                PathGuard parameters_guard("parameters");
                for (const auto &parameter : p.parameters) {
                    PathGuard parameter_guard(parameter.name);
                    named(parameter.name);
                    require(parameters.insert(parameter.name).second, "duplicate parameter");
                    range(parameter, parameter.initial);
                }
            }
        }
        void validate_resources(ValidationContext &context) {
            const auto &p = context.package;
            const auto &capture = p.workspace_capture;
            auto &names = context.names;
            auto &bytes = context.bytes;
            auto &decoded = context.decoded;
            for (const auto &field : p.fields) {
                PathGuard field_guard("fields", field.name);
                resource_name(field.name);
                named(field.name);
                require(names.insert(field.name).second, "duplicate resource name");
                require(!compute::type_name(field.type).empty(), "invalid field type");
                require(
                    field.lifetime == Lifetime::Persistent || field.lifetime == Lifetime::Transient,
                    "invalid field lifetime");
                require(field.domain.has_value() != field.scale.has_value(),
                    "field requires exactly one of domain or scale");
                require(field.initial.empty() || (field.domain && !field.ping_pong &&
                                                     field.lifetime == Lifetime::Persistent),
                    "field assets require fixed persistent single fields");
                if (field.domain) {
                    const auto layout = compute::field_layout({field.type, *field.domain});
                    require(bool(layout), "invalid field domain");
                    require(field.initial.empty() || field.initial.size() == layout->logical_bytes,
                        "invalid field asset size");
                    bytes += layout->storage_bytes * (field.ping_pong ? 2 : 1);
                } else
                    require(std::isfinite(*field.scale) && *field.scale > 0 && *field.scale <= 1,
                        "invalid field scale");
            }
            for (const auto &t : p.textures) {
                PathGuard texture_guard("textures", t.name);
                resource_name(t.name);
                require(capture.profile == WorkspaceCaptureProfile::Legacy ||
                            !t.name.starts_with("workspace."),
                    "reserved workspace view namespace");
                require(names.insert(t.name).second, "duplicate resource name");
                require(t.lifetime == Lifetime::Persistent || t.lifetime == Lifetime::Transient,
                    "invalid texture lifetime");
                require(std::ranges::all_of(t.size.scale,
                            [&](float scale) {
                                return std::isfinite(scale) && scale > 0 && scale <= 2 &&
                                       (p.version == 2 || scale <= 1);
                            }) &&
                            std::ranges::all_of(t.size.padding,
                                [&](unsigned padding) {
                                    return padding <= 128 && (p.version == 2 || padding == 0);
                                }) &&
                            (t.size.width == 0) == (t.size.height == 0) && t.size.width <= 4096 &&
                            t.size.height <= 4096,
                    "invalid texture size");
                require((!t.size.width || (t.size.scale == std::array<float, 2>{1, 1} &&
                                              t.size.padding == std::array<unsigned, 2>{0, 0})),
                    "explicit size and scale/padding are exclusive");
                std::size_t size =
                    static_cast<std::size_t>(t.size.width) * t.size.height * pixel_bytes(t.format);
                if (t.image_depth) {
                    require(p.version == 2 && t.format == Format::R8 && t.image_width >= 1 &&
                                t.image_width <= 256 && t.image_height >= 1 &&
                                t.image_height <= 256 && t.image_depth <= 256 &&
                                t.image.size() == static_cast<std::size_t>(t.image_width) *
                                                      t.image_height * t.image_depth &&
                                !t.ping_pong && t.lifetime == Lifetime::Persistent &&
                                !t.size.width && !t.size.height &&
                                t.size.scale == std::array<float, 2>{1, 1} &&
                                t.size.padding == std::array<unsigned, 2>{0, 0},
                        "invalid R8 volume asset");
                    size = t.image.size();
                    decoded += size;
                } else if (!t.image.empty() && t.format == Format::R8) {
                    require(p.version == 2 && t.image_width && t.image_height &&
                                t.image_width <= 4096 && t.image_height <= 4096 &&
                                t.image.size() ==
                                    static_cast<std::size_t>(t.image_width) * t.image_height,
                        "invalid R8 texture asset");
                    require(!t.ping_pong && t.lifetime == Lifetime::Persistent && !t.size.width &&
                                !t.size.height && t.size.scale == std::array<float, 2>{1, 1} &&
                                t.size.padding == std::array<unsigned, 2>{0, 0},
                        "invalid R8 texture asset storage properties");
                    size = t.image.size();
                    decoded += size;
                } else if (!t.image.empty() && t.format == Format::RGBA16F) {
                    require(p.version == 2 && t.image_width && t.image_height &&
                                t.image_width <= 4096 && t.image_height <= 4096 &&
                                t.image.size() ==
                                    static_cast<std::size_t>(t.image_width) * t.image_height * 8,
                        "invalid RGBA16F raw texture asset");
                    require(!t.ping_pong && t.lifetime == Lifetime::Persistent && !t.size.width &&
                                !t.size.height && t.size.scale == std::array<float, 2>{1, 1} &&
                                t.size.padding == std::array<unsigned, 2>{0, 0},
                        "raw texture asset storage properties are immutable");
                    constexpr std::size_t HIGH_BYTE =
                        std::endian::native == std::endian::little ? 1 : 0;
                    for (std::size_t i = HIGH_BYTE; i < t.image.size(); i += 2)
                        if ((t.image[i] & 0x7c) == 0x7c)
                            fail("RGBA16F raw texture contains nonfinite value");
                    size = t.image.size();
                    decoded += size;
                } else if (!t.image.empty()) {
                    require(t.image_width && t.image_height && t.image_width <= 4096 &&
                                t.image_height <= 4096 &&
                                t.image.size() ==
                                    static_cast<std::size_t>(t.image_width) * t.image_height * 4,
                        "invalid decoded PNG");
                    require(!t.ping_pong && t.lifetime == Lifetime::Persistent &&
                                t.format == Format::RGBA8 && !t.size.width &&
                                t.size.scale == std::array<float, 2>{1, 1} &&
                                t.size.padding == std::array<unsigned, 2>{0, 0},
                        "invalid PNG storage properties");
                    size = t.image.size();
                    decoded += size;
                } else
                    require(!t.image_width && !t.image_height, "missing PNG pixels");
                if (t.first_owner_extent)
                    require(t.lifetime == Lifetime::Persistent && t.image.empty() &&
                                !t.image_depth && !t.image_width && !t.image_height &&
                                !t.size.width && !t.size.height &&
                                t.size.scale == std::array<float, 2>{1, 1} &&
                                t.size.padding == std::array<unsigned, 2>{0, 0},
                        "first_owner textures must be persistent mutable 2D textures");
                bytes += size * (t.ping_pong ? 2 : 1);
            }
            require(decoded <= 64 * MiB, "decoded texture assets exceed 64 MiB");
            if (p.window_lifecycle && p.window_lifecycle->gpu_update &&
                p.window_lifecycle->gpu_update->extent_parameters) {
                const auto [width_index, height_index] =
                    *p.window_lifecycle->gpu_update->extent_parameters;
                const auto width = static_cast<std::uint64_t>(p.parameters[width_index].maximum);
                const auto height = static_cast<std::uint64_t>(p.parameters[height_index].maximum);
                const auto pixels = std::min<std::uint64_t>(width * height, compute::MAX_PIXELS);
                std::size_t reservation = 0;
                for (const auto &texture : p.textures) {
                    if (!texture.first_owner_extent) continue;
                    reservation += static_cast<std::size_t>(pixels) * pixel_bytes(texture.format) *
                                   (texture.ping_pong ? 2 : 1);
                }
                require(bytes <= MAX_INSTANCE_BYTES && reservation <= MAX_INSTANCE_BYTES - bytes,
                    "first_owner texture reservation exceeds instance storage budget");
                bytes += reservation;
            }
            for (const auto &b : p.buffers) {
                PathGuard buffer_guard("buffers", b.name);
                resource_name(b.name);
                require(capture.profile == WorkspaceCaptureProfile::Legacy ||
                            !b.name.starts_with("workspace."),
                    "reserved workspace view namespace");
                require(names.insert(b.name).second, "duplicate resource name");
                require(b.lifetime == Lifetime::Persistent || b.lifetime == Lifetime::Transient,
                    "invalid buffer lifetime");
                require(b.bytes && b.bytes <= 32 * MiB && b.initial.size() <= b.bytes,
                    "invalid buffer size/data");
                bytes += b.bytes * (b.ping_pong ? 2 : 1);
            }
            require(bytes <= MAX_INSTANCE_BYTES, "instance storage exceeds 128 MiB");
        }
        void validate_environment_exports(ValidationContext &context) {
            const auto &p = context.package;
            const auto &env = p.environment;
            const auto validate_export = [&](Ref ref, bool impulse) {
                require(ref.kind == ResourceKind::Texture && ref.index < p.textures.size(),
                    "environment export requires a declared texture");
                const auto &t = p.textures[ref.index];
                require(t.image.empty() && !t.image_depth && t.lifetime == Lifetime::Persistent &&
                            ref.side == (t.ping_pong ? Side::Read : Side::Single),
                    "environment export requires a readable persistent texture");
                require(!impulse ||
                            (t.size.width == 1 && t.size.height == 1 && t.format == Format::RGBA8),
                    "environment emission requires a 1x1 RGBA8 texture");
                require(std::ranges::any_of(p.passes,
                            [&](const Pass &pass) {
                                return pass.phase == Phase::Update &&
                                       std::ranges::any_of(pass.outputs, [&](Ref out) {
                                           return out.kind == ref.kind && out.index == ref.index;
                                       });
                            }),
                    "environment export requires an update producer");
            };
            {
                PathGuard environment_guard("environment");
                if (env.state) {
                    PathGuard state_guard("state");
                    validate_export(*env.state, false);
                }
                if (env.emit) {
                    PathGuard emit_guard("emit");
                    validate_export(*env.emit, true);
                }
            }
        }
        void validate_meshes(ValidationContext &context) {
            const auto &p = context.package;
            auto &names = context.names;
            auto &bytes = context.bytes;
            auto &mesh_names = context.mesh_names;
            std::uint64_t static_indices = 0;
            for (const auto &mesh : p.meshes) {
                PathGuard mesh_guard("meshes", mesh.name);
                label(mesh.name);
                require(mesh_names.insert(mesh.name).second, "duplicate mesh");
                require(mesh.primitive >= Primitive::Points &&
                            mesh.primitive <= Primitive::TriangleStrip,
                    "invalid mesh primitive");
                require(mesh.count && mesh.instances && mesh.count <= MaxInvocations &&
                            mesh.indices.size() <= MaxInvocations,
                    "invalid mesh count");
                static_indices += mesh.indices.size();
                require(static_indices <= MaxInvocations, "static mesh indices exceed 16 MiB");
                bytes += mesh.indices.size() * sizeof(std::uint32_t);
                require(bytes <= MAX_INSTANCE_BYTES, "instance storage exceeds 128 MiB");
                if (mesh.index_stream) {
                    PathGuard stream_guard("index_stream");
                    const auto &stream = *mesh.index_stream;
                    require(p.version == 2 && !p.wasm.empty(),
                        "mesh index stream requires manifest version 2 and WASM");
                    require(mesh.indices.empty() && mesh.drawCountParameter == -1,
                        "index_stream is exclusive of indices and draw_count");
                    require(stream.format == IndexFormat::U16 || stream.format == IndexFormat::U32,
                        "invalid mesh index stream format");
                    require(stream.capacity > 0 && stream.capacity <= MaxInvocations &&
                                stream.bytes() <= wasm::TransferBytesPerTick,
                        "invalid mesh index stream capacity");
                    require(stream.format != IndexFormat::U16 || mesh.count <= 65'536,
                        "u16 index stream cannot address mesh vertex count");
                    require(!names.contains("mesh." + mesh.name + ".indices"),
                        "resource name collides with mesh index stream");
                    bytes += stream.bytes();
                    require(bytes <= MAX_INSTANCE_BYTES, "instance storage exceeds 128 MiB");
                }
                const auto count = mesh.index_stream      ? mesh.index_stream->capacity
                                   : mesh.indices.empty() ? mesh.count
                                                          : mesh.indices.size();
                require(count * static_cast<std::uint64_t>(mesh.instances) <= MaxInvocations,
                    "vertex invocation budget exceeded");
                const auto validate_draw_parameter =
                    [&](int index, std::size_t capacity, std::string_view key) {
                        PathGuard parameter_guard(key);
                        require(index >= -1 && (index < 0 || static_cast<std::size_t>(index) <
                                                                 p.parameters.size()),
                            "invalid mesh count parameter");
                        if (index < 0) return;
                        const auto &parameter = p.parameters[static_cast<std::size_t>(index)];
                        require(p.version == 2 && parameter.initial.type == ValueType::Int &&
                                    parameter.minimum >= 0 &&
                                    parameter.maximum <= static_cast<double>(capacity),
                            "mesh count parameter must be an int with range within capacity");
                    };
                validate_draw_parameter(mesh.drawCountParameter, count, "draw_count");
                validate_draw_parameter(
                    mesh.drawInstancesParameter, mesh.instances, "draw_instances");
                unsigned maximum = mesh.count - 1;
                if (!mesh.indices.empty()) {
                    maximum = *std::max_element(mesh.indices.begin(), mesh.indices.end());
                    require(maximum < mesh.count, "index exceeds vertex count");
                }
                require(mesh.attributes.size() <= 16, "too many attributes");
                std::set<unsigned> locations;
                PathGuard attributes_guard("attributes");
                for (std::size_t attribute_index = 0; attribute_index < mesh.attributes.size();
                    ++attribute_index) {
                    const auto &a = mesh.attributes[attribute_index];
                    IndexGuard attribute_guard(attribute_index);
                    resource_info(p, a.buffer);
                    require(a.buffer.kind == ResourceKind::Buffer && a.buffer.side != Side::Write,
                        "attribute requires readable buffer");
                    require(
                        a.location < 16 && locations.insert(a.location).second &&
                            a.components >= 1 && a.components <= 4 && a.stride &&
                            a.stride <= static_cast<unsigned>(std::numeric_limits<int>::max()) &&
                            a.stride % 4 == 0 && a.offset % 4 == 0,
                        "invalid attribute layout");
                    const auto last = a.divisor ? (mesh.instances - 1) / a.divisor : maximum;
                    const auto end = static_cast<std::uint64_t>(a.offset) +
                                     static_cast<std::uint64_t>(last) * a.stride + a.components * 4;
                    require(
                        end <= p.buffers[a.buffer.index].bytes, "attribute fetch exceeds buffer");
                }
            }
        }
        void validate_window_lifecycle_passes(ValidationContext &context) {
            const auto &p = context.package;
            auto &events = context.events;
            const auto &ordinary_end = context.ordinary_end;
            if (p.window_lifecycle) {
                const auto &profile = *p.window_lifecycle;
                const auto project_index = profile.project_pass();
                const auto &project = p.passes[project_index];
                IndexGuard project_guard(project_index, RootPath{});
                if (profile.worker_version) {
                    require(project.phase == Phase::Update && !project.cpu.empty() &&
                                project.iterations == 1 && project.cpu_parameters.empty() &&
                                !project.compute &&
                                project.outputs.size() <= wasm::WorkerMaxOutputs,
                        "worker requires one parameter-free CPU Update quantum and bounded "
                        "outputs");
                    std::size_t staged_bytes =
                        profile.worker_version == 3 &&
                                (events.contains(Event::Move) || events.contains(Event::Resize) ||
                                    profile.presentation_checkpoints)
                            ? profile.handoff_bytes.value_or(0)
                            : 0;
                    PathGuard outputs_guard("outputs");
                    for (std::size_t output_index = 0; output_index < project.outputs.size();
                        ++output_index) {
                        const auto ref = project.outputs[output_index];
                        IndexGuard output_guard(output_index);
                        std::size_t output_bytes = 0;
                        if (ref.kind == ResourceKind::Buffer) {
                            require(ref.side == Side::Single && ref.index < p.buffers.size() &&
                                        p.buffers[ref.index].lifetime == Lifetime::Persistent &&
                                        !p.buffers[ref.index].ping_pong &&
                                        p.buffers[ref.index].bytes % sizeof(float) == 0,
                                "worker buffer outputs require aligned persistent single-side F32 "
                                "buffers");
                            output_bytes = p.buffers[ref.index].bytes;
                        } else {
                            require(ref.kind == ResourceKind::MeshIndices &&
                                        ref.side == Side::Single && ref.index < p.meshes.size() &&
                                        p.meshes[ref.index].index_stream,
                                "worker outputs require buffers or single-side mesh index streams");
                            output_bytes = p.meshes[ref.index].index_stream->bytes();
                        }
                        require(output_bytes <= wasm::WorkerMaxPayloadBytes - staged_bytes,
                            "worker output payload capacity exceeded");
                        staged_bytes += output_bytes;
                    }
                } else {
                    const auto &initialize = p.passes[0];
                    const auto &observe = p.passes[1];
                    require(
                        initialize.phase == Phase::Initialize && !initialize.cpu.empty() &&
                            initialize.iterations == 1 && initialize.outputs.empty() &&
                            initialize.cpu_parameters.empty() && observe.phase == Phase::Update &&
                            !observe.cpu.empty() && observe.iterations == 1 &&
                            observe.outputs.empty() &&
                            (!profile.capture_projection ? observe.cpu_parameters.empty() : true) &&
                            project.phase == Phase::Update && !project.cpu.empty() &&
                            project.iterations == 1,
                        "window_lifecycle requires initialize, observe and project CPU passes in "
                        "order");
                    require(std::ranges::all_of(project.outputs,
                                [&](Ref ref) {
                                    return ref.kind == ResourceKind::Buffer &&
                                           ref.side == Side::Single &&
                                           ref.index < p.buffers.size() &&
                                           p.buffers[ref.index].lifetime == Lifetime::Persistent &&
                                           !p.buffers[ref.index].ping_pong;
                                }),
                        "window_lifecycle project outputs must be persistent single-side buffers");
                    if (profile.capture_projection) {
                        PathGuard lifecycle_guard("window_lifecycle", RootPath{});
                        PathGuard capture_guard("capture_projection");
                        const auto &capture = *profile.capture_projection;
                        std::set<unsigned> model, history, outputs;
                        {
                            PathGuard model_guard("model_parameters");
                            for (std::size_t parameter_index = 0;
                                parameter_index < capture.model_parameters.size();
                                ++parameter_index) {
                                IndexGuard parameter_guard(parameter_index);
                                const auto index = capture.model_parameters[parameter_index];
                                require(index < p.parameters.size() && model.insert(index).second,
                                    "invalid or duplicate capture model parameter");
                            }
                        }
                        {
                            PathGuard history_guard("history_parameters");
                            for (std::size_t parameter_index = 0;
                                parameter_index < capture.history_parameters.size();
                                ++parameter_index) {
                                IndexGuard parameter_guard(parameter_index);
                                const auto index = capture.history_parameters[parameter_index];
                                require(index < p.parameters.size() &&
                                            history.insert(index).second && !model.contains(index),
                                    "invalid, duplicate or overlapping capture history parameter");
                            }
                        }
                        for (std::size_t parameter_index = 0;
                            parameter_index < project.cpu_parameters.size();
                            ++parameter_index) {
                            const auto index = project.cpu_parameters[parameter_index];
                            IndexGuard project_guard(project_index, RootPath{});
                            PathGuard project_parameters_guard("parameters");
                            IndexGuard project_parameter_guard(parameter_index);
                            require(index < p.parameters.size() && outputs.insert(index).second &&
                                        !model.contains(index) && !history.contains(index),
                                "capture parameters must be disjoint from project outputs");
                        }
                        const std::set<unsigned> observed(
                            observe.cpu_parameters.begin(), observe.cpu_parameters.end());
                        require(
                            observed.size() == observe.cpu_parameters.size() && observed == model,
                            "observe writable parameters must match capture model parameters");
                    }
                }
                const auto raster = [](const Pass &pass, bool render) {
                    return pass.cpu.empty() && !pass.compute && !pass.transform_feedback &&
                           (render || (!pass.depth_attachment &&
                                          pass.depth_test == DepthTest::Disabled)) &&
                           std::ranges::all_of(pass.inputs, [render](const Binding &binding) {
                               return binding.resource.kind == ResourceKind::Texture ||
                                      binding.resource.kind == ResourceKind::Source ||
                                      (render && binding.resource.kind == ResourceKind::Field);
                           });
                };
                if (profile.handoff_field) {
                    require(!profile.worker_version && profile.handoff_bytes &&
                                *profile.handoff_field < p.fields.size(),
                        "handoff field requires synchronous handoff");
                    const auto &field = p.fields[*profile.handoff_field];
                    require(
                        field.domain && !field.ping_pong && field.lifetime == Lifetime::Persistent,
                        "handoff requires fixed persistent single field");
                    auto layout = compute::field_layout({field.type, *field.domain});
                    require(layout && layout->logical_bytes < *profile.handoff_bytes,
                        "handoff field too large");
                }
                if (!profile.compute_schedule.empty()) {
                    require(!profile.worker_version && p.continuations.empty() &&
                                profile.compute_schedule.size() <= MAX_PASSES &&
                                std::ranges::all_of(p.fields,
                                    [](const Field &f) {
                                        return f.domain && f.lifetime == Lifetime::Persistent;
                                    }),
                        "compute schedule requires synchronous fixed persistent fields");
                    auto first = profile.raster_begin();
                    auto end = first;
                    while (end < ordinary_end && p.passes[end].compute &&
                           p.passes[end].phase == Phase::Update)
                        ++end;
                    for (auto j = end; j < ordinary_end; ++j)
                        require(p.passes[j].phase == Phase::Render,
                            "scheduled updates must form a single compute batch");
                    std::set<unsigned> covered;
                    std::uint64_t dispatches = 0;
                    for (const auto &group : profile.compute_schedule) {
                        require(group.repeat && group.repeat <= MAX_ITERATIONS &&
                                    group.index <= MAX_ITERATIONS && !group.passes.empty() &&
                                    group.passes.size() <= MAX_PASSES && group.minimum > 0 &&
                                    (group.gate || group.minimum == 1),
                            "invalid compute group");
                        if (group.gate) {
                            require(*group.gate < p.parameters.size() &&
                                        std::ranges::find(project.cpu_parameters, *group.gate) !=
                                            project.cpu_parameters.end(),
                                "compute gate must be written by Project");
                            const auto type = p.parameters[*group.gate].initial.type;
                            require(type == ValueType::Int || type == ValueType::Bool,
                                "compute gate must be int or bool");
                        }
                        for (auto j : group.passes) {
                            require(j >= first && j < end, "scheduled pass outside compute batch");
                            covered.insert(j);
                            dispatches += std::uint64_t(group.repeat) * p.passes[j].iterations;
                        }
                    }
                    require(covered.size() == end - first && dispatches <= 512,
                        "incomplete or oversized compute schedule");
                }
                bool presented = false, kernel_update = false;
                for (std::size_t i = profile.raster_begin(); i < ordinary_end; ++i) {
                    IndexGuard pass_guard(i, RootPath{});
                    const auto &pass = p.passes[i];
                    if (pass.phase == Phase::Update) {
                        if (pass.compute) {
                            require(pass.cpu.empty() && !presented,
                                "window_lifecycle kernels must be portable Update passes before "
                                "render");
                            kernel_update = true;
                            continue;
                        }
                        require(!profile.worker_version && !presented && raster(pass, false) &&
                                    pass.blocks.empty() && pass.mesh == -1 &&
                                    !pass.outputs.empty() &&
                                    std::ranges::all_of(pass.outputs,
                                        [](Ref ref) { return ref.kind == ResourceKind::Texture; }),
                            "window_lifecycle updates require fullscreen raster writing private "
                            "textures");
                        continue;
                    }
                    require(
                        pass.phase == Phase::Render && raster(pass, true) && !pass.outputs.empty(),
                        "window_lifecycle render requires raster passes");
                    const bool final =
                        pass.outputs.size() == 1 &&
                        pass.outputs.front() == Ref{ResourceKind::Output, 0, Side::Single};
                    if (final) {
                        require(!pass.depth_attachment && pass.clear == !presented,
                            "window_lifecycle final passes must clear first, preserve later and "
                            "have "
                            "no named depth");
                        presented = true;
                    } else {
                        require(!presented && std::ranges::all_of(pass.outputs,
                                                  [&](Ref ref) {
                                                      return ref.kind == ResourceKind::Texture &&
                                                             ref.index < p.textures.size() &&
                                                             ref.side == Side::Single &&
                                                             !p.textures[ref.index].ping_pong &&
                                                             p.textures[ref.index].lifetime ==
                                                                 Lifetime::Transient;
                                                  }),
                            "window_lifecycle intermediates require transient single-side textures "
                            "before output");
                    }
                    require(std::ranges::all_of(pass.blocks,
                                [&](const Binding &binding) {
                                    return std::ranges::find(project.outputs, binding.resource) !=
                                           project.outputs.end();
                                }),
                        "window_lifecycle render blocks require declared project buffer outputs");
                }
                require(p.fields.empty() || kernel_update,
                    "window_lifecycle fields require a portable Update kernel");
                if (profile.gpu_update) {
                    bool update_tail = false;
                    bool group_written = false;
                    for (std::size_t pass_index = 0; pass_index < ordinary_end; ++pass_index) {
                        IndexGuard pass_guard(pass_index, RootPath{});
                        const auto &pass = p.passes[pass_index];
                        if (pass.phase == Phase::Update && pass.compute) update_tail = true;
                        if (pass.phase == Phase::Update && pass.cpu.empty() && !pass.compute &&
                            !pass.transform_feedback && !pass.depth_attachment &&
                            pass.depth_test == DepthTest::Disabled && pass.mesh == -1 &&
                            !pass.outputs.empty() &&
                            std::ranges::all_of(pass.outputs,
                                [](Ref output) { return output.kind == ResourceKind::Texture; }))
                            update_tail = true;
                        const bool writes_group =
                            std::ranges::any_of(pass.outputs, [&](Ref output) {
                                return output.kind == ResourceKind::Texture &&
                                       output.index < p.textures.size() &&
                                       p.textures[output.index].first_owner_extent;
                            });
                        if (!writes_group) continue;
                        group_written = true;
                        require(profile.gpu_update->extent_parameters &&
                                    pass.phase == Phase::Update &&
                                    std::ranges::all_of(pass.outputs,
                                        [&](Ref output) {
                                            return output.kind == ResourceKind::Texture &&
                                                   output.index < p.textures.size() &&
                                                   p.textures[output.index].first_owner_extent;
                                        }),
                            "first_owner textures may only be written by dedicated Update passes");
                    }
                    require(update_tail,
                        "gpu_update requires a portable kernel or private texture Update pass");
                    if (profile.gpu_update->extent_parameters)
                        require(
                            group_written, "first_owner extent group requires an Update producer");
                }
            }
        }
        void validate_passes(ValidationContext &context) {
            const auto &p = context.package;
            const auto &capture = p.workspace_capture;
            auto &parameters = context.parameters;
            auto &pass_names = context.pass_names;
            auto &source_bytes = context.source_bytes;
            const auto &ordinary_end = context.ordinary_end;
            auto &phase = context.phase;
            auto &presentation = context.presentation;
            auto &workspace_view_used = context.workspace_view_used;
            auto &produced = context.produced;
            auto &index_producers = context.index_producers;
            auto &any_index_producer = context.any_index_producer;
            auto &cleared_depth = context.cleared_depth;
            auto &cleared_depth_count = context.cleared_depth_count;
            for (std::size_t pass_index = 0; pass_index < p.passes.size(); ++pass_index) {
                IndexGuard pass_guard(pass_index, RootPath{});
                const auto &pass = p.passes[pass_index];
                if (std::ranges::any_of(p.continuations, [&](const ContinuationDeclaration &decl) {
                        return decl.begin == pass_index;
                    })) {
                    require(presentation, "execution profile requires render output");
                    phase = Phase::Initialize;
                    produced.clear();
                    cleared_depth_count = 0;
                    index_producers.fill(false);
                    presentation = false;
                }
                if (std::ranges::any_of(p.continuations, [&](const ContinuationDeclaration &decl) {
                        return std::ranges::any_of(
                            decl.slices, [&](const ContinuationSlice &slice) {
                                return slice.begin == pass_index;
                            });
                    })) {
                    produced.clear();
                    cleared_depth_count = 0;
                }
                label(pass.name);
                require(pass_names.insert(pass.name).second, "duplicate pass name");
                require(pass.phase >= Phase::Initialize && pass.phase <= Phase::Render &&
                            pass.phase >= phase,
                    "phases must be ordered initialize, update, render");
                if (pass.phase != phase) {
                    produced.clear();
                    cleared_depth_count = 0;
                    phase = pass.phase;
                }
                const bool cpu_pass = !pass.cpu.empty();
                const bool compute_pass = pass.compute;
                require(
                    pass.workspace_items >= WorkspaceItems::None &&
                        pass.workspace_items <= WorkspaceItems::Foreground &&
                        (pass.workspace_items == WorkspaceItems::None ||
                            (capture.scene == WorkspaceScene::ItemCards &&
                                pass.phase == Phase::Render && !compute_pass && !cpu_pass &&
                                !pass.transform_feedback && pass.iterations == 1 && !pass.clear)),
                    "workspace items require an uncleared scene raster render pass");
                const bool lifecycle_output =
                    p.window_lifecycle && pass_index < ordinary_end &&
                    pass.phase == Phase::Render && pass.outputs.size() == 1 &&
                    pass.outputs.front() == Ref{ResourceKind::Output, 0, Side::Single};
                require(pass.blend >= BlendMode::None && pass.blend <= BlendMode::DestinationOver,
                    "invalid blend mode");
                const bool custom_blend =
                    pass.blend != BlendMode::None && pass.blend != BlendMode::Premultiplied;
                if (custom_blend) {
                    const bool lifecycle_blend =
                        lifecycle_output && !pass.clear && pass.blend == BlendMode::DestinationOver;
                    require(p.version == 2 && !compute_pass && !cpu_pass &&
                                !pass.transform_feedback && !pass.outputs.empty() &&
                                (lifecycle_blend ||
                                    std::ranges::all_of(pass.outputs,
                                        [&](Ref ref) {
                                            return ref.kind == ResourceKind::Texture &&
                                                   ref.index < p.textures.size() &&
                                                   p.textures[ref.index].image.empty() &&
                                                   !p.textures[ref.index].image_depth;
                                        })),
                        "custom blend modes require version 2 raster passes with owned texture "
                        "outputs");
                    if (!lifecycle_blend && (pass.blend == BlendMode::DestinationIn ||
                                                pass.blend == BlendMode::SourceIn ||
                                                pass.blend == BlendMode::DestinationOver)) {
                        require(std::ranges::all_of(pass.outputs,
                                    [&](Ref ref) {
                                        const auto format = p.textures[ref.index].format;
                                        return format == Format::RGBA8 ||
                                               format == Format::RGBA16F ||
                                               format == Format::RGBA32F;
                                    }),
                            "alpha-dependent blend modes require RGBA texture outputs");
                    }
                }
                require(pass.depth_test == DepthTest::Disabled ||
                            pass.depth_test == DepthTest::Less ||
                            pass.depth_test == DepthTest::LessEqual,
                    "invalid depth test");
                if (pass.depth_test != DepthTest::Disabled) {
                    require(p.version == 2 && !compute_pass && !cpu_pass &&
                                !pass.transform_feedback &&
                                (lifecycle_output ||
                                    (pass.phase == Phase::Render && pass.outputs.size() == 1 &&
                                        pass.outputs.front().kind == ResourceKind::Output) ||
                                    (!pass.outputs.empty() &&
                                        std::ranges::all_of(pass.outputs,
                                            [&](Ref ref) {
                                                return ref.kind == ResourceKind::Texture &&
                                                       ref.index < p.textures.size() &&
                                                       p.textures[ref.index].image.empty() &&
                                                       !p.textures[ref.index].image_depth;
                                            }))),
                        "depth test requires a version 2 raster pass with private texture or "
                        "window "
                        "lifecycle outputs");
                }
                if (pass.depth_attachment) {
                    PathGuard depth_guard("depth_attachment");
                    const auto &depth = *pass.depth_attachment;
                    label(depth.name);
                    require(!depth.name.starts_with(compute::detail::SAMPLER_PREFIX) &&
                                !depth.name.starts_with(compute::detail::SIZE_PREFIX),
                        "depth attachment name uses a generated helper prefix");
                    const auto clear_end = cleared_depth.begin() + cleared_depth_count;
                    require(p.version == 2 && pass.depth_test != DepthTest::Disabled &&
                                !compute_pass && !cpu_pass && !pass.transform_feedback &&
                                !pass.outputs.empty() &&
                                ((pass.phase == Phase::Render && pass.outputs.size() == 1 &&
                                     pass.outputs.front().kind == ResourceKind::Output &&
                                     !lifecycle_output) ||
                                    std::ranges::all_of(pass.outputs,
                                        [&](Ref ref) {
                                            return ref.kind == ResourceKind::Texture &&
                                                   ref.index < p.textures.size() &&
                                                   p.textures[ref.index].image.empty() &&
                                                   !p.textures[ref.index].image_depth;
                                        })),
                        "depth attachment requires a version 2 raster pass with private depth_test "
                        "outputs");
                    const bool initialized =
                        std::find(cleared_depth.begin(), clear_end, depth.name) != clear_end;
                    if (!depth.clear) {
                        PathGuard load_guard("load");
                        require(initialized,
                            "depth attachment load has no earlier same-phase clear: " + depth.name);
                    } else if (!initialized) {
                        cleared_depth[cleared_depth_count++] = depth.name;
                    }
                }
                require(pass.iterations >= 1 && pass.iterations <= MAX_ITERATIONS,
                    "invalid pass iterations");
                require(!pass.fused || compute_pass, "only compute passes can be fused");
                require(pass.mesh >= -1 && (pass.mesh < 0 || static_cast<std::size_t>(pass.mesh) <
                                                                 p.meshes.size()),
                    "invalid pass mesh");
                require(
                    pass.inputs.size() <= 32 && pass.blocks.size() <= 32, "too many pass bindings");
                source_bytes += pass.kernel.size();
                if (cpu_pass) {
                    PathGuard cpu_guard("cpu");
                    label(pass.cpu);
                    require(p.version == 2 && !p.wasm.empty() && pass.phase != Phase::Render &&
                                !pass.compute && pass.kernel.empty() && pass.vertex.empty() &&
                                pass.fragment.empty() && pass.inputs.empty() &&
                                pass.blocks.empty() && pass.mesh < 0 && !pass.transform_feedback &&
                                pass.blend == BlendMode::None && !pass.clear &&
                                pass.varyings.empty(),
                        "CPU pass requires WASM and initialize/update phase without GPU state");
                    std::set<unsigned> writable_parameters;
                    {
                        PathGuard parameters_guard("parameters");
                        for (std::size_t parameter_index = 0;
                            parameter_index < pass.cpu_parameters.size();
                            ++parameter_index) {
                            IndexGuard parameter_guard(parameter_index);
                            const auto index = pass.cpu_parameters[parameter_index];
                            require(index < p.parameters.size() &&
                                        writable_parameters.insert(index).second,
                                "invalid or duplicate CPU writable parameter");
                        }
                    }
                } else
                    require(pass.cpu_parameters.empty(), "CPU parameters require a CPU pass");
                std::string field_helpers;
                if (!compute_pass && !cpu_pass) {
                    PathGuard inputs_guard("inputs");
                    for (const auto &binding : pass.inputs) {
                        PathGuard binding_guard(binding.name);
                        if (binding.resource.kind != ResourceKind::Field) continue;
                        require(
                            binding.resource.index < p.fields.size(), "invalid render field ref");
                        auto helper = compute::sample_source(
                            binding.name, p.fields[binding.resource.index].type);
                        require(bool(helper), helper ? "" : helper.error());
                        field_helpers += *helper;
                    }
                }
                if (cpu_pass) {
                    require(
                        std::ranges::all_of(pass.outputs,
                            [&](Ref ref) {
                                return (ref.kind == ResourceKind::Buffer &&
                                           ref.index < p.buffers.size() &&
                                           p.buffers[ref.index].lifetime == Lifetime::Persistent &&
                                           p.buffers[ref.index].bytes % 4 == 0) ||
                                       (ref.kind == ResourceKind::Field &&
                                           ref.index < p.fields.size() &&
                                           p.fields[ref.index].lifetime == Lifetime::Persistent) ||
                                       (ref.kind == ResourceKind::MeshIndices &&
                                           ref.index < p.meshes.size() &&
                                           p.meshes[ref.index].index_stream);
                            }),
                        "CPU outputs must be persistent buffers, fields or mesh index streams");
                } else if (compute_pass) {
                    require(pass.phase != Phase::Render && !pass.kernel.empty() &&
                                pass.vertex.empty() && pass.fragment.empty() &&
                                pass.blocks.empty() && pass.mesh < 0 && !pass.transform_feedback &&
                                pass.blend == BlendMode::None && !pass.clear &&
                                pass.varyings.empty(),
                        "compute passes require a kernel, initialize/update phase, and no raster "
                        "state");
                    require(std::ranges::all_of(pass.inputs,
                                [&](const Binding &binding) {
                                    return binding.resource.kind == ResourceKind::Field &&
                                           binding.resource.index < p.fields.size();
                                }) &&
                                std::ranges::all_of(pass.outputs,
                                    [&](Ref ref) {
                                        return ref.kind == ResourceKind::Field &&
                                               ref.index < p.fields.size();
                                    }),
                        "compute passes may access only declared fields");
                    if (pass.fused) {
                        PathGuard fused_guard("fused");
                        require(pass.iterations >= 2, "fused pass needs two or more iterations");
                        for (const Ref output : pass.outputs) {
                            const auto &field = p.fields[output.index];
                            const auto bound = std::ranges::count_if(pass.inputs,
                                [&](const Binding &b) { return b.resource.index == output.index; });
                            const bool from_read =
                                std::ranges::any_of(pass.inputs, [&](const Binding &b) {
                                    return b.resource.index == output.index &&
                                           b.resource.side == Side::Read;
                                });
                            require(output.side == Side::Write && field.ping_pong && bound == 1 &&
                                        from_read,
                                "fused outputs must write a ping-pong field that the pass reads "
                                "once from its read side");
                            bool small = false;
                            if (field.domain) {
                                const auto layout =
                                    compute::field_layout({field.type, *field.domain});
                                small = layout && layout->elements <= MAX_FUSED_ELEMENTS;
                            }
                            require(small,
                                "fused fields need a fixed domain of at most 65536 elements");
                        }
                    }
                    const auto descriptor = kernel_descriptor(p, pass);
                    auto valid_kernel = compute::validate_kernel(descriptor);
                    {
                        PathGuard kernel_guard("kernel");
                        require(bool(valid_kernel), valid_kernel ? "" : valid_kernel.error());
                    }
                } else {
                    require(pass.kernel.empty(), "kernel source requires a compute pass");
                    {
                        PathGuard vertex_guard("vertex");
                        require(!pass.vertex.empty(), "missing vertex shader");
                    }
                    source_bytes += shader_source(p, pass.vertex, true, field_helpers).size();
                    source_bytes += shader_source(p, pass.fragment, false, field_helpers).size();
                    {
                        PathGuard vertex_guard("vertex");
                        validate_stage(p, pass.vertex);
                    }
                    {
                        PathGuard fragment_guard("fragment");
                        validate_stage(p, pass.fragment);
                    }
                }
                require(source_bytes <= MaxSource, "assembled shader source exceeds 4 MiB");
                std::vector<Ref> reads, writes = pass.outputs;
                std::set<std::string> bindings;
                PathGuard inputs_guard("inputs");
                for (const auto &binding : pass.inputs) {
                    PathGuard binding_guard(binding.name);
                    named(binding.name);
                    require(!binding.name.starts_with(compute::detail::SAMPLER_PREFIX) &&
                                !binding.name.starts_with(compute::detail::SIZE_PREFIX),
                        "input name uses a generated helper prefix");
                    require(!parameters.contains(binding.name) &&
                                bindings.insert(binding.name).second &&
                                binding.name != "hypr_delta" && binding.name != "hypr_elapsed" &&
                                binding.name != "hypr_progress" &&
                                binding.name != "hypr_iteration" &&
                                binding.name != "hypr_iterations" && binding.name != "hypr_seed",
                        "duplicate/colliding sampler binding");
                    require(binding.resource.kind == ResourceKind::Source ||
                                binding.resource.kind == ResourceKind::Texture ||
                                binding.resource.kind == ResourceKind::Field ||
                                binding.resource.kind == ResourceKind::WorkspaceView ||
                                (binding.resource.kind == ResourceKind::WorkspaceItem &&
                                    pass.workspace_items != WorkspaceItems::None),
                        "sampler requires a texture, field, or workspace item");
                    if (binding.resource.kind == ResourceKind::WorkspaceView ||
                        binding.resource.kind == ResourceKind::WorkspaceItem) {
                        require(pass.phase == Phase::Render && !compute_pass && !cpu_pass &&
                                    !pass.transform_feedback,
                            "workspace views require raster render inputs");
                        workspace_view_used = true;
                        for (const auto *stage : {&pass.vertex, &pass.fragment})
                            forbid_runtime_uniform(*stage, binding.name);
                    }
                    require(capture.profile == WorkspaceCaptureProfile::Legacy ||
                                binding.resource.kind != ResourceKind::Source,
                        "workspace capture cannot use legacy source inputs");
                    require(compute_pass ? binding.resource.kind == ResourceKind::Field
                                         : binding.resource.kind != ResourceKind::Field ||
                                               pass.phase == Phase::Render,
                        "fields are readable only by kernels and render passes");
                    if (binding.resource.kind == ResourceKind::Field && !compute_pass) {
                        // sample_source already validated above when building field_helpers.
                        for (const auto &parameter : p.parameters)
                            require(parameter.name != packed_field_sampler_name(binding.name) &&
                                        parameter.name != packed_field_size_name(binding.name) &&
                                        parameter.name != "hc_read_" + binding.name,
                                "field helper collides with parameter: " + binding.name);
                    }
                    reads.push_back(binding.resource);
                }
                PathGuard blocks_guard("blocks");
                for (const auto &binding : pass.blocks) {
                    PathGuard binding_guard(binding.name);
                    named(binding.name);
                    require(
                        !parameters.contains(binding.name) && bindings.insert(binding.name).second,
                        "duplicate/colliding block binding");
                    require(binding.resource.kind == ResourceKind::Buffer, "block requires buffer");
                    reads.push_back(binding.resource);
                }
                if (pass.mesh >= 0) {
                    const auto &mesh = p.meshes[pass.mesh];
                    if (mesh.index_stream) {
                        PathGuard mesh_guard("mesh");
                        require(pass.phase == Phase::Render && !compute_pass && !cpu_pass &&
                                    !pass.transform_feedback,
                            "mesh index streams may only be consumed by raster render passes");
                        require(index_producers[pass.mesh],
                            "mesh index stream read before CPU producer");
                    }
                    for (const auto &a : mesh.attributes) reads.push_back(a.buffer);
                }
                if (pass.transform_feedback) {
                    require(pass.phase != Phase::Render && pass.outputs.empty() &&
                                pass.fragment.empty() && !pass.varyings.empty() &&
                                pass.varyings.size() <= 64 && pass.blend == BlendMode::None,
                        "invalid transform feedback pass");
                    require(pass.mesh >= 0, "transform feedback requires a named mesh");
                    if (pass.mesh >= 0) {
                        const auto &mesh = p.meshes[pass.mesh];
                        require(mesh.drawCountParameter < 0 && mesh.drawInstancesParameter < 0,
                            "transform feedback mesh cannot use dynamic counts");
                        require(mesh.indices.empty() && mesh.primitive != Primitive::TriangleStrip,
                            "transform feedback requires a non-indexed points, lines, or triangles "
                            "mesh");
                    }
                    require(pass.feedback.kind == ResourceKind::Buffer, "feedback requires buffer");
                    writes.push_back(pass.feedback);
                    std::set<std::string> varyings;
                    PathGuard varyings_guard("feedback");
                    PathGuard varying_list_guard("varyings");
                    for (std::size_t varying_index = 0; varying_index < pass.varyings.size();
                        ++varying_index) {
                        const auto &v = pass.varyings[varying_index];
                        IndexGuard varying_guard(varying_index);
                        named(v);
                        require(varyings.insert(v).second, "duplicate feedback varying");
                    }
                } else if (!compute_pass && !cpu_pass) {
                    require(!pass.fragment.empty() && !writes.empty() && pass.varyings.empty(),
                        "raster pass requires fragment and outputs");
                }
                if (compute_pass) {
                    const auto &first = p.fields[pass.outputs.front().index];
                    for (const auto output : pass.outputs) {
                        const auto &field = p.fields[output.index];
                        require(field.domain == first.domain && field.scale == first.scale,
                            "compute outputs must have equal logical domains");
                    }
                }
                require(writes.size() <= MAX_TEXTURES, "too many outputs");
                for (auto read : reads) {
                    const auto [ping, life] = resource_info(p, read);
                    (void)ping;
                    require(read.kind != ResourceKind::Output && read.side != Side::Write,
                        "invalid read reference");
                    if (life == Lifetime::Transient)
                        require(produced.contains({read.kind, read.index}),
                            "transient resource read before producer in same phase");
                }
                std::set<std::pair<ResourceKind, unsigned>> outputs;
                for (auto write : writes) {
                    const auto [ping, life] = resource_info(p, write);
                    (void)ping;
                    require(write.kind != ResourceKind::Source && write.side != Side::Read,
                        "invalid write reference");
                    require(
                        outputs.insert({write.kind, write.index}).second, "duplicate pass output");
                    if (write.kind == ResourceKind::Output) {
                        require(pass.phase == Phase::Render && writes.size() == 1,
                            "output must be sole render attachment");
                        presentation = true;
                    } else
                        require(pass.phase != Phase::Render || life == Lifetime::Transient,
                            "render cannot write persistent resources");
                    if (compute_pass) {
                        require(
                            write.kind == ResourceKind::Field, "compute outputs must be fields");
                    } else if (!pass.transform_feedback && !cpu_pass) {
                        require(write.kind == ResourceKind::Output ||
                                    write.kind == ResourceKind::Texture,
                            "raster outputs require textures");
                        if (write.kind == ResourceKind::Texture) {
                            const auto &t = p.textures[write.index];
                            require(
                                t.image.empty() && !t.image_depth, "texture asset is read-only");
                            if (life == Lifetime::Transient)
                                require(
                                    pass.clear || (!t.ping_pong &&
                                                      produced.contains({write.kind, write.index})),
                                    "transient attachment must be cleared before preserving its "
                                    "contents");
                        }
                    }
                    for (auto read : reads)
                        if (read.kind == write.kind && read.index == write.index)
                            require(read.side == Side::Read && write.side == Side::Write,
                                "resource feedback requires opposite ping sides");
                    if (write.kind == ResourceKind::MeshIndices)
                        index_producers[write.index] = any_index_producer[write.index] = true;
                }
                // A pass's own writes do not satisfy its first iteration's dependencies.
                produced.insert(outputs.begin(), outputs.end());
            }
        }
        void validate_package_closure(ValidationContext &context) {
            const auto &p = context.package;
            const auto &capture = p.workspace_capture;
            const auto &presentation = context.presentation;
            const auto &workspace_view_used = context.workspace_view_used;
            const auto &any_index_producer = context.any_index_producer;
            for (std::size_t i = 0; i < p.meshes.size(); ++i) {
                PathGuard mesh_guard("meshes", p.meshes[i].name);
                PathGuard stream_guard("index_stream");
                require(!p.meshes[i].index_stream || any_index_producer[i],
                    "mesh index stream requires a CPU producer");
            }
            require(presentation, "package requires a render pass writing output");
            require(capture.profile == WorkspaceCaptureProfile::Legacy || workspace_view_used,
                "workspace capture requires a declared view input");
        }
    }  // namespace
    void validate(const Package &p) {
        ValidationContext context(p);
        validate_events(context);
        // Lexically reject malformed stages before capture/continuation
        // classifiers scan them for borrowed images.
        for (std::size_t i = 0; i < p.passes.size(); ++i) {
            const auto &pass = p.passes[i];
            IndexGuard pass_guard(i, RootPath{});
            {
                PathGuard vertex_guard("vertex");
                require_lexically_valid(pass.vertex, "vertex shader");
            }
            {
                PathGuard fragment_guard("fragment");
                require_lexically_valid(pass.fragment, "fragment shader");
            }
        }
        validate_capture_environment(context);
        validate_continuations(context);
        validate_gpu_update_extents(context);
        validate_window_lifecycle_profile(context);
        validate_counts_and_parameters(context);
        validate_resources(context);
        validate_environment_exports(context);
        validate_meshes(context);
        validate_window_lifecycle_passes(context);
        validate_passes(context);
        validate_package_closure(context);
    }
}  // namespace hyprimate::shader::package_detail
namespace hyprimate::shader {
    using namespace package_detail;
    bool valid_continuation_records(const ContinuationDeclaration &decl,
        std::uint32_t count,
        std::span<const std::byte> bytes) noexcept {
        const auto &l = decl.limits;
        if (!count || count > l.packet_records || !l.stride || l.stride % 4 ||
            decl.lanes.size() != l.stride / 4 || count > l.packet_bytes / l.stride ||
            bytes.size() != std::size_t(count) * l.stride)
            return false;
        for (std::size_t i = 0; i < count; ++i) {
            for (const auto &lane : decl.lanes) {
                if (lane.offset % 4 || lane.offset > l.stride - 4) return false;
                std::uint32_t bits;
                std::memcpy(&bits, bytes.data() + i * l.stride + lane.offset, sizeof bits);
                switch (lane.kind) {
                    case animation::RecordLaneKind::F32:
                        if (!std::isfinite(std::bit_cast<float>(bits)) || lane.constrained)
                            return false;
                        break;
                    case animation::RecordLaneKind::Zero:
                        if (bits || lane.constrained) return false;
                        break;
                    case animation::RecordLaneKind::I32:
                    case animation::RecordLaneKind::U32: {
                        const std::int64_t value = lane.kind == animation::RecordLaneKind::I32
                                                       ? std::bit_cast<std::int32_t>(bits)
                                                       : std::int64_t(bits);
                        if (lane.constrained && (value < lane.minimum || value > lane.maximum))
                            return false;
                        break;
                    }
                    default:
                        return false;
                }
            }
        }
        return true;
    }
    std::expected<void, std::string> validate_package(const Package &package) {
        try {
            validate(package);
            return {};
        } catch (const std::exception &error) {
            return std::unexpected(error.what());
        }
    }
    std::expected<void, std::string> validate_values(const Package &package, const Values &values) {
        try {
            require(values.size() == package.parameters.size(), "parameter value count mismatch");
            {
                PathGuard parameters_guard("parameters");
                for (std::size_t i = 0; i < values.size(); ++i) {
                    PathGuard parameter_guard(package.parameters[i].name);
                    range(package.parameters[i], values[i]);
                }
            }
            return {};
        } catch (const std::exception &error) {
            return std::unexpected(error.what());
        }
    }
}  // namespace hyprimate::shader

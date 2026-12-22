// libFuzzer harness for semantic package validation
// (src/shader/PackageValidation.cpp) through the real
// hyprimate::shader::validate_package entry point.
//
// The input is not fed to the JSON front end: it drives a small structured
// builder that assembles a programmatic hyprimate::shader::Package in
// layers (events and bounds, parameters, textures/fields/buffers/meshes,
// then passes whose shader bodies mix canonical templates, inserted fuzz
// slices and token soup), so most inputs survive trivial front-end checks
// and spend their budget inside semantic validation. Every count, name,
// body and payload is bounded by construction; numeric fields may still
// hold out-of-range, non-finite or overflowing values for the validator
// to reject. Accept and reject are both fine: the harness only requires
// validation to return, deterministically, on the same package.
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "shader/Package.hpp"

namespace {
    using namespace hyprimate::shader;
    namespace compute = hyprimate::compute;

    constexpr std::size_t K_MAX_INPUT_BYTES = 16384;
    constexpr std::size_t K_MAX_BODY_BYTES = 2048;
    constexpr std::size_t K_MAX_PAYLOAD_BYTES = 512;

    // Bounded cursor over the fuzz input. Every read advances the cursor
    // (or yields a default at end of input), so generated sizes are
    // decided by the bytes but can never run away from them.
    struct Reader {
        const std::uint8_t *data = nullptr;
        std::size_t size = 0;
        std::size_t pos = 0;

        std::uint8_t byte() noexcept {
            return pos < size ? data[pos++] : std::uint8_t{0};
        }
        // Value in [0, bound); bound must be positive and small.
        unsigned below(unsigned bound) noexcept {
            return byte() % bound;
        }
        bool chance(unsigned percent) noexcept {
            return below(100) < percent;
        }
        std::size_t remaining() const noexcept {
            return size - pos;
        }
        // Raw input slice: sometimes everything left (bounded by limit),
        // usually a short run. Bytes are consumed in order.
        template <class Bytes = std::string>
        Bytes take(std::size_t limit) {
            const std::size_t want =
                below(4) == 0 ? limit : below(static_cast<unsigned>(limit) + 1U);
            const std::size_t count = std::min({want, limit, remaining()});
            if (!count) return {};
            const auto *first = data + pos;
            pos += count;
            return Bytes(first, first + count);
        }
        // Exactly count raw bytes (zero padding at end of input).
        std::vector<std::uint8_t> take_exact(std::size_t count) {
            const auto available = std::min(count, remaining());
            std::vector<std::uint8_t> out(count);
            if (available) std::copy_n(data + pos, available, out.begin());
            pos += available;
            return out;
        }
        template <std::size_t N>
        std::string_view pick(const std::array<std::string_view, N> &options) {
            return options[below(static_cast<unsigned>(N))];
        }
        template <typename E, std::size_t N>
        E pick_enum(const std::array<E, N> &options) {
            return options[below(static_cast<unsigned>(N))];
        }
    };

    // Finite-biased float: templates, small-decimal values derived from
    // bytes, and occasionally raw bits (NaN and infinity included).
    float fuzz_float(Reader &reader) {
        switch (reader.below(10)) {
            case 0:
                return -2.0F;
            case 1:
                return -0.5F;
            case 2:
                return 0.0F;
            case 3:
                return 0.25F;
            case 4:
                return 1.0F;
            case 5:
                return 2.0F;
            case 6:
                return 10.0F;
            case 7:
                return static_cast<float>(static_cast<int>(reader.byte()) - 128) / 16.0F;
            case 8: {
                const std::uint32_t pair =
                    std::uint32_t{reader.byte()} | std::uint32_t{reader.byte()} << 8U;
                return static_cast<float>(static_cast<int>(pair) - 32768) / 256.0F;
            }
            default: {
                std::uint32_t bits = 0;
                for (int i = 0; i < 4; ++i) bits |= std::uint32_t{reader.byte()} << (8 * i);
                return std::bit_cast<float>(bits);
            }
        }
    }

    // Identifier-shaped name (first char a letter or underscore mostly),
    // with occasional empty, reserved-prefix and double-underscore shapes.
    std::string fuzz_name(Reader &reader) {
        if (reader.below(12) == 0) return {};
        const unsigned length = 1 + reader.below(12);
        std::string name;
        name.reserve(length + 8);
        for (unsigned i = 0; i < length; ++i) {
            const unsigned span = i == 0 ? 53U : 63U;
            const unsigned v = reader.below(span);
            if (v < 26U)
                name += static_cast<char>('a' + v);
            else if (v < 52U)
                name += static_cast<char>('A' + (v - 26U));
            else if (i != 0 && v < 62U)
                name += static_cast<char>('0' + (v - 52U));
            else
                name += '_';
        }
        if (reader.below(16) == 0) name = "hypr_" + name;
        if (reader.below(16) == 0) name += "__x";
        return name;
    }

    std::string fuzz_shader_body(Reader &reader, unsigned kind) {
        // kind: 0 vertex, 1 fragment, 2 kernel.
        constexpr std::string_view kVertex =
            "out vec2 hypr_uv; out vec4 nextPosition; void main() { hypr_uv=vec2(0.0); "
            "nextPosition=vec4(0.0); gl_Position=vec4(0.0); }\n";
        constexpr std::string_view kFragment =
            "layout(location=0) out vec4 color; void main() { "
            "color=hypr_sample_source(hypr_uv); }\n";
        constexpr std::string_view kKernel = "void kernel(ivec3 id) { }\n";
        const std::string_view template_body = kind == 0   ? kVertex
                                               : kind == 2 ? kKernel
                                                           : kFragment;
        std::string body;
        switch (reader.below(4)) {
            case 0:
                body = std::string(template_body);
                break;
            case 1: {  // Canonical template with a fuzz slice inserted.
                body = std::string(template_body);
                const std::size_t at = reader.below(static_cast<unsigned>(body.size()) + 1U);
                body.insert(at, reader.take(256));
                break;
            }
            case 2:  // Raw fuzz slice as the whole body.
                body = reader.take(K_MAX_BODY_BYTES);
                break;
            default: {  // Token soup from GLSL fragments and separators.
                constexpr std::array<std::string_view, 28> kSnippets{"#version 300 es\n",
                    "#define GAIN 1.0\n",
                    "uniform float gain;\n",
                    "layout(location=0) out vec4 color;\n",
                    "void main() {",
                    "color = vec4(GAIN);",
                    "}",
                    "// comment\n",
                    "/* block */",
                    "/* unterminated",
                    "\\\n",
                    "hypr_sample_source(hypr_uv)",
                    "gl_Position = vec4(0.0);",
                    "out vec2 hypr_uv;\n",
                    "void kernel(ivec3 id) { }",
                    "return;",
                    "1e999",
                    "\\",
                    "\x01",
                    "#extension GL_EXT_shader_framebuffer_fetch : require\n",
                    "struct S { float x; };\n",
                    "float helper(float x) { return x; }\n",
                    "in vec2 uv;\n",
                    "discard;\n",
                    "hypr_iteration",
                    "##",
                    "#",
                    "else {\n"};
                constexpr std::array<std::string_view, 6> kSeparators{
                    "", " ", "\n", "\\\n", " /*c*/ ", "\t"};
                const unsigned pieces = reader.below(20);
                for (unsigned i = 0; i < pieces; ++i) {
                    body += reader.pick(kSnippets);
                    body += reader.pick(kSeparators);
                    if (body.size() > K_MAX_BODY_BYTES) break;
                }
                break;
            }
        }
        if (body.size() > K_MAX_BODY_BYTES) body.resize(K_MAX_BODY_BYTES);
        return body;
    }

    Ref fuzz_ref(Reader &reader) {
        constexpr std::array kKinds{ResourceKind::Source,
            ResourceKind::Output,
            ResourceKind::Texture,
            ResourceKind::Buffer,
            ResourceKind::Field,
            ResourceKind::Destination,
            ResourceKind::Original,
            ResourceKind::Processed};
        constexpr std::array kSides{Side::Single, Side::Read, Side::Write};
        return Ref{reader.pick_enum(kKinds),
            static_cast<std::uint16_t>(reader.below(4)),
            reader.pick_enum(kSides)};
    }

    Parameter make_parameter(Reader &reader) {
        constexpr std::array kTypes{ValueType::Float,
            ValueType::Int,
            ValueType::Bool,
            ValueType::Vec2,
            ValueType::Vec3,
            ValueType::Vec4};
        Parameter parameter;
        parameter.name = fuzz_name(reader);
        parameter.initial.type = reader.pick_enum(kTypes);
        const unsigned components = parameter.initial.type == ValueType::Vec2   ? 2U
                                    : parameter.initial.type == ValueType::Vec3 ? 3U
                                    : parameter.initial.type == ValueType::Vec4 ? 4U
                                                                                : 1U;
        for (unsigned i = 0; i < components; ++i) parameter.initial.numbers[i] = fuzz_float(reader);
        parameter.initial.integer = parameter.initial.type == ValueType::Bool
                                        ? static_cast<int>(reader.below(3))
                                        : static_cast<int>(reader.byte()) - 128;
        constexpr float kMax = std::numeric_limits<float>::max();
        switch (reader.below(6)) {
            case 0:
                parameter.minimum = -kMax;
                parameter.maximum = kMax;
                break;
            case 1:
                parameter.minimum = -1.0F;
                parameter.maximum = 1.0F;
                break;
            case 2:
                parameter.minimum = 0.0F;
                parameter.maximum = 1.0F;
                break;
            case 3:
                parameter.minimum = 1.0F;
                parameter.maximum = -1.0F;
                break;
            case 4:
                parameter.minimum = -10.0F;
                parameter.maximum = 10.0F;
                break;
            default:
                parameter.minimum = fuzz_float(reader);
                parameter.maximum = fuzz_float(reader);
                break;
        }
        return parameter;
    }

    Texture make_texture(Reader &reader) {
        constexpr std::array kFormats{Format::R8,
            Format::RG8,
            Format::RGBA8,
            Format::R16F,
            Format::RG16F,
            Format::RGBA16F,
            Format::R32F,
            Format::RG32F,
            Format::RGBA32F};
        constexpr std::array kBytesPerPixel{1U, 2U, 4U, 2U, 4U, 8U, 4U, 8U, 16U};
        constexpr std::array kLifetimes{Lifetime::Persistent, Lifetime::Transient};
        Texture texture;
        texture.name = fuzz_name(reader);
        const unsigned format_index = reader.below(static_cast<unsigned>(kFormats.size()));
        texture.format = kFormats[format_index];
        texture.size.width = reader.below(8) == 0 ? reader.below(4096) : reader.below(16);
        texture.size.height = reader.below(8) == 0 ? reader.below(4096) : reader.below(16);
        texture.size.scale = {fuzz_float(reader), fuzz_float(reader)};
        texture.size.padding = {reader.below(8), reader.below(8)};
        texture.lifetime = reader.pick_enum(kLifetimes);
        texture.ping_pong = reader.chance(30);
        texture.linear = reader.chance(30);
        texture.repeat = reader.chance(30);
        texture.first_owner_extent = reader.chance(15);
        if (reader.below(3) == 0) {  // Small exact-size image payload.
            texture.size.width = 1 + reader.below(3);
            texture.size.height = 1 + reader.below(3);
            texture.image_depth = 1 + reader.below(2);
            texture.image_width = texture.size.width;
            texture.image_height = texture.size.height;
            const std::size_t count = std::size_t{texture.size.width} * texture.size.height *
                                      texture.image_depth * kBytesPerPixel[format_index];
            if (count < K_MAX_PAYLOAD_BYTES) texture.image = reader.take_exact(count);
        } else if (reader.chance(30)) {
            texture.image = reader.take<std::vector<std::uint8_t>>(64);
            texture.image_width = reader.below(16);
            texture.image_height = reader.below(16);
            texture.image_depth = reader.below(4);
        }
        return texture;
    }

    Field make_field(Reader &reader) {
        constexpr std::array kScalars{
            compute::Element::Float, compute::Element::Int, compute::Element::Uint};
        constexpr std::array kLifetimes{Lifetime::Persistent, Lifetime::Transient};
        Field field;
        field.name = fuzz_name(reader);
        field.type.scalar = reader.pick_enum(kScalars);
        field.type.lanes = 1 + reader.below(5);
        if (reader.chance(50))
            field.domain =
                compute::Domain{1 + reader.below(8), 1 + reader.below(8), 1 + reader.below(4)};
        if (reader.chance(30)) field.scale = fuzz_float(reader);
        field.lifetime = reader.pick_enum(kLifetimes);
        field.ping_pong = reader.chance(30);
        return field;
    }

    Buffer make_buffer(Reader &reader) {
        constexpr std::array kLifetimes{Lifetime::Persistent, Lifetime::Transient};
        Buffer buffer;
        buffer.name = fuzz_name(reader);
        switch (reader.below(5)) {
            case 0:
                buffer.bytes = reader.below(256);
                break;
            case 1:
                buffer.bytes = reader.below(65536);
                break;
            case 2:
                buffer.bytes = std::size_t{1024 * 1024};
                break;
            case 3:
                buffer.bytes = std::size_t{4} << 30U;
                break;
            default:
                buffer.bytes = reader.below(4096);
                break;
        }
        buffer.lifetime = reader.pick_enum(kLifetimes);
        buffer.ping_pong = reader.chance(30);
        if (reader.chance(40))
            buffer.initial = reader.take<std::vector<std::uint8_t>>(K_MAX_PAYLOAD_BYTES);
        return buffer;
    }

    Mesh make_mesh(Reader &reader) {
        constexpr std::array kPrimitives{
            Primitive::Points, Primitive::Lines, Primitive::Triangles, Primitive::TriangleStrip};
        constexpr std::array kSides{Side::Single, Side::Read, Side::Write};
        Mesh mesh;
        mesh.name = fuzz_name(reader);
        mesh.primitive = reader.pick_enum(kPrimitives);
        mesh.count = reader.below(8) == 0 ? 0 : 1 + reader.below(64);
        mesh.instances = reader.below(8) == 0 ? 0 : 1 + reader.below(16);
        mesh.drawCountParameter = static_cast<int>(reader.below(5)) - 1;
        mesh.drawInstancesParameter = static_cast<int>(reader.below(5)) - 1;
        const unsigned attributes = reader.below(3);
        for (unsigned i = 0; i < attributes; ++i) {
            Attribute attribute;
            attribute.location = reader.below(16);
            attribute.components = reader.below(8) == 0 ? 0 : 1 + reader.below(4);
            attribute.stride = reader.below(64);
            attribute.offset = reader.below(64);
            attribute.divisor = reader.below(4);
            attribute.buffer = Ref{ResourceKind::Buffer,
                static_cast<std::uint16_t>(reader.below(3)),
                reader.pick_enum(kSides)};
            mesh.attributes.push_back(attribute);
        }
        const unsigned indices = reader.below(17);
        for (unsigned i = 0; i < indices; ++i) mesh.indices.push_back(reader.below(65536));
        if (reader.chance(20))
            mesh.index_stream = IndexStream{
                reader.below(2) == 0 ? IndexFormat::U16 : IndexFormat::U32, reader.below(1024)};
        return mesh;
    }

    Package build_package(Reader &reader) {
        Package package;
        package.version = reader.chance(80) ? SPEC_VERSION : 2;
        if (reader.chance(15)) {  // Small WASM bytes; requires version 2.
            package.version = 2;
            package.wasm = reader.take(128);
        }
        if (!reader.chance(70)) {
            constexpr std::array kEvents{Event::Open,
                Event::Close,
                Event::Move,
                Event::Resize,
                Event::Workspace,
                Event::Wallpaper};
            package.events.clear();
            for (const Event event : kEvents)
                if (reader.chance(50)) package.events.push_back(event);
        }
        if (reader.chance(30))
            for (float &bound : package.bounds) bound = fuzz_float(reader);
        package.blur_mask = reader.chance(20);
        if (reader.chance(20)) package.environment.original = true;
        if (reader.chance(10)) package.environment.processed = true;
        if (reader.chance(10)) {
            package.environment.interactions = true;
            package.environment.channel =
                reader.chance(50) ? std::string("fuzz") : fuzz_name(reader);
        }

        const unsigned parameters = reader.below(5);
        for (unsigned i = 0; i < parameters; ++i)
            package.parameters.push_back(make_parameter(reader));
        if (!package.parameters.empty() || reader.chance(20)) {
            std::uint64_t mask = 0;
            for (int i = 0; i < 4; ++i) mask |= std::uint64_t{reader.byte()} << (8 * i);
            package.live_parameter_mask = mask;
        }
        const unsigned textures = reader.below(4);
        for (unsigned i = 0; i < textures; ++i) package.textures.push_back(make_texture(reader));
        const unsigned fields = reader.below(3);
        for (unsigned i = 0; i < fields; ++i) package.fields.push_back(make_field(reader));
        const unsigned buffers = reader.below(3);
        for (unsigned i = 0; i < buffers; ++i) package.buffers.push_back(make_buffer(reader));
        const unsigned meshes = reader.below(2);
        for (unsigned i = 0; i < meshes; ++i) package.meshes.push_back(make_mesh(reader));

        constexpr std::array kPhases{Phase::Initialize, Phase::Update, Phase::Render};
        constexpr std::array kBlends{BlendMode::None,
            BlendMode::Premultiplied,
            BlendMode::Additive,
            BlendMode::Maximum,
            BlendMode::DestinationIn,
            BlendMode::SourceIn,
            BlendMode::DestinationOver};
        constexpr std::array kDepthTests{
            DepthTest::Disabled, DepthTest::Less, DepthTest::LessEqual};
        constexpr std::array kIterations{0U, 1U, 1U, 1U, 2U, 3U, 32U, 33U};
        constexpr std::array<std::string_view, 6> kBindingNames{
            "source", "destination", "tex", "input", "hypr_source", ""};
        const unsigned pass_count = reader.below(10) < 7U ? 1 : 1 + reader.below(3);
        unsigned phase_index = 0;
        for (unsigned p = 0; p < pass_count; ++p) {
            Pass pass;
            pass.name = fuzz_name(reader);
            if (reader.chance(40) && phase_index < 2)
                phase_index += reader.below(static_cast<unsigned>(3U - phase_index));
            pass.phase = kPhases[phase_index];
            pass.compute = reader.chance(15);
            if (pass.compute) {
                pass.kernel = fuzz_shader_body(reader, 2);
            } else {
                pass.vertex = fuzz_shader_body(reader, 0);
                pass.fragment = fuzz_shader_body(reader, 1);
            }
            const unsigned inputs = reader.below(3);
            for (unsigned i = 0; i < inputs; ++i) {
                Binding binding;
                binding.name =
                    reader.chance(50) ? std::string(reader.pick(kBindingNames)) : fuzz_name(reader);
                binding.resource = fuzz_ref(reader);
                pass.inputs.push_back(binding);
            }
            if (reader.chance(20)) {
                Binding block;
                block.name = fuzz_name(reader);
                block.resource = fuzz_ref(reader);
                pass.blocks.push_back(block);
            }
            const unsigned outputs = reader.below(8) == 0 ? 2 : 1;
            for (unsigned i = 0; i < outputs; ++i) {
                if (pass.compute) {
                    constexpr std::array kComputeKinds{ResourceKind::Buffer,
                        ResourceKind::Field,
                        ResourceKind::Texture,
                        ResourceKind::Output};
                    pass.outputs.push_back(Ref{reader.pick_enum(kComputeKinds),
                        static_cast<std::uint16_t>(reader.below(3)),
                        Side::Write});
                } else if (p == 0 || i == 0 || reader.chance(60)) {
                    pass.outputs.push_back(Ref{ResourceKind::Output, 0, Side::Single});
                } else if (!package.textures.empty() && reader.chance(60)) {
                    pass.outputs.push_back(Ref{ResourceKind::Texture,
                        static_cast<std::uint16_t>(
                            reader.below(static_cast<unsigned>(package.textures.size()))),
                        Side::Single});
                } else {
                    pass.outputs.push_back(Ref{ResourceKind::Output,
                        static_cast<std::uint16_t>(reader.below(2)),
                        Side::Single});
                }
            }
            const unsigned varyings = reader.below(3);
            for (unsigned i = 0; i < varyings; ++i) pass.varyings.push_back(fuzz_name(reader));
            if (reader.chance(20))
                pass.mesh = package.meshes.empty()
                                ? reader.below(2) == 0 ? -1 : 0
                                : static_cast<int>(reader.below(
                                      static_cast<unsigned>(package.meshes.size() + 1)));
            pass.iterations = reader.pick_enum(kIterations);
            pass.blend = reader.pick_enum(kBlends);
            pass.depth_test = reader.pick_enum(kDepthTests);
            if (reader.chance(10))
                pass.depth_attachment =
                    DepthAttachmentOptions{fuzz_name(reader), reader.chance(50), reader.chance(50)};
            pass.transform_feedback = reader.chance(10);
            pass.clear = reader.chance(80);
            if (pass.transform_feedback && reader.chance(50))
                pass.feedback = Ref{ResourceKind::Buffer, 0, Side::Write};
            package.passes.push_back(std::move(pass));
        }
        constexpr std::array kTimings{WindowTiming::Fixed, WindowTiming::Natural};
        package.window_timing = reader.pick_enum(kTimings);
        return package;
    }
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!data || size == 0 || size > K_MAX_INPUT_BYTES) return 0;
    Reader reader{data, size, 0};
    const Package package = build_package(reader);
    // Accept and reject are both interesting: validation must return an
    // expected either way, with a non-empty diagnostic on rejection, and
    // must produce the identical outcome when repeated on the same
    // package (no leaked validation state between calls).
    const auto first = validate_package(package);
    const auto second = validate_package(package);
    if (first.has_value() != second.has_value()) std::abort();
    if (!first.has_value() && (first.error().empty() || first.error() != second.error()))
        std::abort();
    return 0;
}

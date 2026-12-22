// Frontend contract tests: the production-generated fade pair translates to
// matched SPIR-V interfaces through Phase B, authored diagnostics keep their
// line numbers across the header promotion, and untrusted or inconsistent
// input is rejected with stage-qualified errors. argv[1] is the effects root.
//
// The SPIR-V scan below uses raw word constants on purpose: this TU includes
// SPIRV-Cross (through Gles2Compiler.hpp), whose spirv.hpp shares its include
// guard with glslang's spirv.hpp11, so the two can never be mixed here.
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "shader/Gles2Compiler.hpp"
#include "shader/Gles2SourceFrontend.hpp"
#include "shader/Package.hpp"

namespace {
    using hyprimate::shader::compile_gles2_sources;
    using hyprimate::shader::Gles2Stage;
    using hyprimate::shader::load_package;
    using hyprimate::shader::raster_sources;
    using hyprimate::shader::translate_gles2;
    using hyprimate::shader::validate_package;

    // SPIR-V constants for the word scan; stable across SPIR-V versions.
    constexpr std::uint32_t OP_NAME = 5, OP_VARIABLE = 59, OP_DECORATE = 71;
    constexpr std::uint32_t STORAGE_UNIFORM_CONSTANT = 0, STORAGE_INPUT = 1, STORAGE_OUTPUT = 3;
    constexpr std::uint32_t DECORATION_LOCATION = 30, DECORATION_BINDING = 33;
    constexpr std::uint32_t SPIRV_MAGIC = 0x07230203U;

    void check(bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string{message});
    }

    [[nodiscard]] hyprimate::shader::Package load_fade(const std::string &effects_root) {
        // NOLINTNEXTLINE(misc-const-correctness): moved from below
        auto loaded = load_package(effects_root + "/fade/effect.json");
        check(static_cast<bool>(loaded), loaded ? "" : loaded.error().c_str());
        const auto validated = validate_package(*loaded);
        check(static_cast<bool>(validated), validated ? "" : validated.error().c_str());
        check(loaded->passes.size() == 1, "fade declares one render pass");
        return std::move(*loaded);
    }

    // One user (non-builtin) variable of a scanned module.
    struct ScannedVariable {
        std::optional<std::uint32_t> location;
        std::optional<std::uint32_t> binding;
    };

    // Literal string operand of an OpName instruction: words 2..count-1
    // pack four little-endian bytes each, NUL-terminated.
    [[nodiscard]] std::string literal_string(
        const std::vector<std::uint32_t> &words, std::size_t offset, std::uint32_t count) {
        std::string text;
        for (std::uint32_t index = 2; index < count; ++index) {
            const std::uint32_t word = words[offset + index];
            for (std::size_t byte = 0; byte < 4; ++byte) {
                const char character = static_cast<char>((word >> (byte * 8)) & 0xFFU);
                if (character == '\0') return text;
                text += character;
            }
        }
        return text;
    }

    // Minimal SPIR-V word scan: names and automatic-mapping decorations of
    // the user variables of one storage class.
    [[nodiscard]] std::map<std::string, ScannedVariable> scan_user_variables(
        const std::vector<std::uint32_t> &words, std::uint32_t storage) {
        check(words.size() >= 5 && words[0] == SPIRV_MAGIC, "SPIR-V magic word");
        std::map<std::uint32_t, std::string> names;
        std::map<std::uint32_t, std::uint32_t> storages;
        std::map<std::string, ScannedVariable> decorated;
        std::size_t offset = 5;  // the 5-word SPIR-V header precedes the instruction stream
        while (offset < words.size()) {
            const std::uint32_t header = words[offset];
            const std::uint32_t count = header >> 16;
            const std::uint32_t opcode = header & 0xFFFFU;
            check(count >= 1 && offset + count <= words.size(), "SPIR-V instruction bounds");
            if (opcode == OP_NAME && count >= 3) {
                const std::string name = literal_string(words, offset, count);
                // Built-ins (gl_Position, ...) carry no OpName; user names never start with gl_.
                if (!name.empty() && !name.starts_with("gl_")) names[words[offset + 1]] = name;
            } else if (opcode == OP_VARIABLE && count >= 4) {
                storages[words[offset + 2]] = words[offset + 3];
            } else if (opcode == OP_DECORATE && count >= 4) {
                const auto named = names.find(words[offset + 1]);
                if (named != names.end()) {
                    auto &variable = decorated[named->second];
                    if (words[offset + 2] == DECORATION_LOCATION)
                        variable.location = words[offset + 3];
                    else if (words[offset + 2] == DECORATION_BINDING)
                        variable.binding = words[offset + 3];
                }
            }
            offset += count;
        }
        std::map<std::string, ScannedVariable> scanned;
        for (const auto &[id, name] : names) {
            const auto storageIt = storages.find(id);
            if (storageIt == storages.end() || storageIt->second != storage) continue;
            const auto decorationIt = decorated.find(name);
            scanned[name] =
                decorationIt == decorated.end() ? ScannedVariable{} : decorationIt->second;
        }
        return scanned;
    }

    void fade_production_sources(const std::string &effects_root) {
        const auto package = load_fade(effects_root);
        const auto sources = raster_sources(package, package.passes.front());
        const auto compiled = compile_gles2_sources(sources.vertex, sources.fragment);
        check(static_cast<bool>(compiled), compiled ? "" : compiled.error().c_str());

        // Both stages emitted a module.
        check(compiled->vertex.front() == SPIRV_MAGIC, "vertex SPIR-V magic word");
        check(compiled->fragment.front() == SPIRV_MAGIC, "fragment SPIR-V magic word");

        // Both stages translate through the Phase B compiler.
        const auto vertexTranslation = translate_gles2(compiled->vertex, Gles2Stage::Vertex);
        check(static_cast<bool>(vertexTranslation),
            vertexTranslation ? "" : vertexTranslation.error().c_str());
        const auto fragmentTranslation = translate_gles2(compiled->fragment, Gles2Stage::Fragment);
        check(static_cast<bool>(fragmentTranslation),
            fragmentTranslation ? "" : fragmentTranslation.error().c_str());

        // Matching interface: the generated pair shares exactly the hypr_uv
        // varying, and automatic location mapping gave it one location on
        // both sides (the generated source states no location for it).
        const auto vertexOutputs = scan_user_variables(compiled->vertex, STORAGE_OUTPUT);
        const auto fragmentInputs = scan_user_variables(compiled->fragment, STORAGE_INPUT);
        check(vertexOutputs.size() == 1 && vertexOutputs.count("hypr_uv") == 1,
            "hypr_uv is the only vertex output");
        check(fragmentInputs.size() == 1 && fragmentInputs.count("hypr_uv") == 1,
            "hypr_uv is the only fragment input");
        const auto vertexLocation = vertexOutputs.at("hypr_uv").location;
        const auto fragmentLocation = fragmentInputs.at("hypr_uv").location;
        check(vertexLocation && fragmentLocation && *vertexLocation == *fragmentLocation,
            "automatic location mapping is consistent across the pair");

        // Automatic binding mapping: the fragment's source sampler carries
        // a binding the generated source never stated.
        const auto fragmentSamplers =
            scan_user_variables(compiled->fragment, STORAGE_UNIFORM_CONSTANT);
        check(fragmentSamplers.count("hypr_source") == 1,
            "hypr_source is reflected as the fragment sampler");
        check(fragmentSamplers.at("hypr_source").binding.has_value(),
            "hypr_source carries an automatic binding");
    }

    void authored_line_numbers_survive_promotion(const std::string &effects_root) {
        const auto package = load_fade(effects_root);
        const auto sources = raster_sources(package, package.passes.front());
        // The recipe puts "#line 1" immediately before the authored body.
        const auto directive = sources.fragment.rfind("#line 1\n");
        check(directive != std::string::npos, "recipe emits a #line directive");

        std::string broken = sources.fragment;
        // Corrupt the authored coverage line; its authored number must
        // survive promotion because "#line 1" resets counting.
        std::size_t cursor = directive + std::string_view{"#line 1\n"}.size();
        unsigned authored_line = 1;
        std::size_t target_start = std::string::npos, target_end = std::string::npos;
        while (cursor < broken.size()) {
            const auto newline = broken.find('\n', cursor);
            const std::string_view line = std::string_view{broken}.substr(
                cursor, newline == std::string::npos ? std::string_view::npos : newline - cursor);
            if (line.find("float coverage") != std::string_view::npos) {
                target_start = cursor;
                target_end = newline == std::string::npos ? broken.size() : newline;
                break;
            }
            if (newline == std::string::npos) break;
            cursor = newline + 1;
            ++authored_line;
        }
        check(target_start != std::string::npos, "fade body has the coverage line");
        broken.replace(target_start, target_end - target_start, "float coverage = ;;;");

        const auto compiled = compile_gles2_sources(sources.vertex, broken);
        check(!compiled, "corrupted body must not compile");
        check(compiled.error().starts_with("fragment compile"), compiled.error().c_str());
        check(compiled.error().find(":" + std::to_string(authored_line) + ":") != std::string::npos,
            "the diagnostic carries the authored line number");
    }

    void untrusted_header_rejected() {
        // A source that did not come from the generated recipe is rejected
        // before any parse, naming the stage.
        const auto compiled =
            compile_gles2_sources("#version 310 es\nvoid main() { gl_Position = vec4(0.0); }\n",
                "#version 300 es\nprecision highp float;\nout vec4 color;\n"
                "void main() { color = vec4(1.0); }\n");
        check(!compiled, "a non-generated header is not trusted");
        check(compiled.error().starts_with("vertex source header"), compiled.error().c_str());
    }

    void compile_rejection_is_stage_qualified() {
        const auto compiled =
            compile_gles2_sources("#version 300 es\nvoid main() { gl_Position = ; }\n",
                "#version 300 es\nprecision highp float;\nout vec4 color;\n"
                "void main() { color = vec4(1.0); }\n");
        check(!compiled, "syntax error must not compile");
        check(compiled.error().starts_with("vertex compile"), compiled.error().c_str());
    }

    void inconsistent_pair_rejected_at_link() {
        // Same trusted header on both sides, but the varyings disagree:
        // the failure is the link, qualified by the stage pair.
        const auto compiled = compile_gles2_sources(
            "#version 300 es\nout float hypr_x;\n"
            "void main() { hypr_x = 1.0; gl_Position = vec4(0.0); }\n",
            "#version 300 es\nprecision highp float;\nin vec2 hypr_x;\nout vec4 color;\n"
            "void main() { color = vec4(hypr_x.x, hypr_x.y, 0.0, 1.0); }\n");
        check(!compiled, "mismatched varyings must not compile");
        check(compiled.error().starts_with("vertex+fragment link"), compiled.error().c_str());
    }
}  // namespace

int main(int argc, char *const *argv) {
    if (argc < 2) {
        std::cerr << "usage: gles2-source-frontend-tests <effects-root>\n";
        return EXIT_FAILURE;
    }
    int result = EXIT_SUCCESS;
    try {
        fade_production_sources(argv[1]);
        authored_line_numbers_survive_promotion(argv[1]);
        untrusted_header_rejected();
        compile_rejection_is_stage_qualified();
        inconsistent_pair_rejected_at_link();
    } catch (const std::exception &error) {
        std::cerr << "gles2 source frontend tests failed: " << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    return result;
}
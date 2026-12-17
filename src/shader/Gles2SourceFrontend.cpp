// Isolated ESSL 300 -> SPIR-V frontend for the GLES 2.0 sidecar. Only this
// unit and the sidecar libraries link glslang; hyprimate.so never does. See
// the header for the contract.
#include <SPIRV/GlslangToSpv.h>
#include <SPIRV/Logger.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include "Gles2SourceFrontend.hpp"

namespace hyprimate::shader {
    namespace {
        // The exact first line the production recipe emits; promoting it is
        // the only edit the frontend makes to either source. Both sides are
        // the same length, so no line number after the header moves.
        constexpr std::string_view GENERATED_HEADER = "#version 300 es\n";
        constexpr std::string_view PROMOTED_HEADER = "#version 310 es\n";

        // glslang keeps process-wide state and reference-counts
        // InitializeProcess/FinalizeProcess, so a balanced guard per call is
        // safe and keeps the sidecar free of global compiler lifetime.
        class GlslangProcess {
          public:
            GlslangProcess() : ok_(glslang::InitializeProcess()) {
            }
            ~GlslangProcess() {
                if (ok_) glslang::FinalizeProcess();
            }
            GlslangProcess(const GlslangProcess &) = delete;
            GlslangProcess &operator=(const GlslangProcess &) = delete;
            bool ready() const noexcept {
                return ok_;
            }

          private:
            bool ok_;
        };

        std::string trimmed(const char *log) {
            std::string text = log ? log : "";
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                                        text.back() == ' ' || text.back() == '\t'))
                text.pop_back();
            return text.empty() ? "(no glslang log)" : text;
        }

        // Rejects anything that is not the trusted generated recipe header
        // and returns the promoted source with every later byte unchanged.
        [[nodiscard]] std::expected<std::string, std::string> promote_header(
            std::string_view source, std::string_view stage) {
            if (!source.starts_with(GENERATED_HEADER))
                return std::unexpected(std::string{stage} +
                                       " source header: source must open with the "
                                       "generated '#version 300 es' line");
            if (source.find('\0') != std::string_view::npos)
                return std::unexpected(
                    std::string{stage} + " compile: embedded NUL in shader source");
            std::string promoted;
            promoted.reserve(source.size());
            promoted.append(PROMOTED_HEADER);
            promoted.append(source.substr(GENERATED_HEADER.size()));
            return promoted;
        }

        // One stage configured for the OpenGL client with automatic location
        // and binding mapping, matching the ESSL 310 dialect the promoted
        // header declares. EShLanguage/EShLang*/EShMsg*/ENoProfile are at
        // global scope in the pinned glslang; the client/target enums are in
        // namespace glslang.
        void configure_stage(glslang::TShader &shader, EShLanguage language) {
            shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 310);
            shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
            shader.setAutoMapLocations(true);
            shader.setAutoMapBindings(true);
            shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        }

        [[nodiscard]] std::expected<void, std::string> emit_stage(
            const glslang::TIntermediate &intermediate,
            std::vector<std::uint32_t> &words,
            std::string_view stage) {
            spv::SpvBuildLogger logger;
            glslang::GlslangToSpv(intermediate, words, &logger);
            if (words.empty())
                return std::unexpected(std::string{stage} +
                                       " SPIR-V emission produced no module: " +
                                       trimmed(logger.getAllMessages().c_str()));
            return {};
        }
    }  // namespace

    std::expected<Gles2FrontendSpirv, std::string> compile_gles2_sources(
        std::string_view vertex_source, std::string_view fragment_source) {
        const GlslangProcess process;
        if (!process.ready()) return std::unexpected("glslang: InitializeProcess failed");

        const auto vertex_text = promote_header(vertex_source, "vertex");
        if (!vertex_text) return std::unexpected(vertex_text.error());
        const auto fragment_text = promote_header(fragment_source, "fragment");
        if (!fragment_text) return std::unexpected(fragment_text.error());

        // The promoted strings back the parsed sources; they are declared
        // before the shaders so they outlive parse, link and emission.
        const char *vertex_pointer = vertex_text->c_str();
        const char *fragment_pointer = fragment_text->c_str();

        glslang::TShader vertex{EShLangVertex};
        glslang::TShader fragment{EShLangFragment};
        vertex.setStrings(&vertex_pointer, 1);
        fragment.setStrings(&fragment_pointer, 1);
        configure_stage(vertex, EShLangVertex);
        configure_stage(fragment, EShLangFragment);

        if (!vertex.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            return std::unexpected(std::string{"vertex compile: "} + trimmed(vertex.getInfoLog()));
        if (!fragment.parse(GetDefaultResources(), 310, ENoProfile, false, false, EShMsgSpvRules))
            return std::unexpected(
                std::string{"fragment compile: "} + trimmed(fragment.getInfoLog()));

        // Declared after the shaders so the program is destroyed (and
        // unlinked from them) first.
        glslang::TProgram program;
        program.addShader(&vertex);
        program.addShader(&fragment);
        if (!program.link(EShMsgSpvRules))
            return std::unexpected(
                std::string{"vertex+fragment link: "} + trimmed(program.getInfoLog()));

        // Automatic location/binding mapping is a separate program step in
        // the pinned glslang; link alone leaves varyings undecorated.
        if (!program.mapIO())
            return std::unexpected(std::string{"vertex+fragment link: I/O mapping failed: "} +
                                   trimmed(program.getInfoLog()));

        const glslang::TIntermediate *vertex_intermediate = program.getIntermediate(EShLangVertex);
        const glslang::TIntermediate *fragment_intermediate =
            program.getIntermediate(EShLangFragment);
        if (!vertex_intermediate || !fragment_intermediate)
            return std::unexpected("link: glslang produced no stage intermediate");

        Gles2FrontendSpirv spirv;
        if (auto emitted = emit_stage(*vertex_intermediate, spirv.vertex, "vertex"); !emitted)
            return std::unexpected(emitted.error());
        if (auto emitted = emit_stage(*fragment_intermediate, spirv.fragment, "fragment"); !emitted)
            return std::unexpected(emitted.error());
        return spirv;
    }
}  // namespace hyprimate::shader
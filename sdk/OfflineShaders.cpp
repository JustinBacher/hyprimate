// Offline glslang semantic validation: production-generated sources only,
// no EGL/GLES context, no SPIR-V rules, no effect execution.
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glslang/Include/BaseTypes.h>
#include <glslang/Include/intermediate.h>
#include <glslang/MachineIndependent/localintermediate.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include "../src/compute/KernelSource.hpp"
#include "OfflineShaders.hpp"

namespace hyprimate::sdk {
    namespace {
        // glslang keeps process-wide state; construct once per validation
        // run and finalize before any TShader/TProgram is destroyed.
        class GlslangProcess {
          public:
            GlslangProcess() : ok(glslang::InitializeProcess()) {
            }
            ~GlslangProcess() {
                if (ok) glslang::FinalizeProcess();
            }
            GlslangProcess(const GlslangProcess &) = delete;
            GlslangProcess &operator=(const GlslangProcess &) = delete;
            bool ready() const noexcept {
                return ok;
            }

          private:
            bool ok;
        };

        std::string trimmed(const char *log) {
            std::string text = log ? log : "";
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                                        text.back() == ' ' || text.back() == '\t'))
                text.pop_back();
            return text.empty() ? "(no glslang log)" : text;
        }

        // The "#version ..." line that selected the source profile.
        std::string profile_of(std::string_view source) {
            const auto at = source.find("#version");
            if (at == std::string_view::npos) return "(no #version profile)";
            const auto end = source.find('\n', at);
            std::string profile(source.substr(
                at, end == std::string_view::npos ? std::string_view::npos : end - at));
            while (!profile.empty() && (profile.back() == '\r' || profile.back() == ' '))
                profile.pop_back();
            return profile;
        }

        std::string_view phase_name(shader::Phase phase) noexcept {
            switch (phase) {
                case shader::Phase::Initialize:
                    return "Initialize";
                case shader::Phase::Update:
                    return "Update";
                case shader::Phase::Render:
                    return "Render";
            }
            return "unknown";
        }

        std::string_view stage_name(EShLanguage stage) noexcept {
            switch (stage) {
                case EShLangVertex:
                    return "vertex";
                case EShLangFragment:
                    return "fragment";
                case EShLangCompute:
                    return "compute";
                default:
                    return "unknown";
            }
        }

        // Shared diagnostic context: package pass, phase and route. Stage
        // and profile are appended per shader below.
        std::string base_context(
            const shader::Pass &pass, std::size_t index, std::string_view route) {
            return "pass '" + pass.name + "' (#" + std::to_string(index) + ", phase " +
                   std::string(phase_name(pass.phase)) + ", route " + std::string(route) + ")";
        }

        struct StageSource {
            EShLanguage stage;
            std::string_view source;
        };

        // Normal ES parse/link only: validation environment (no client, no
        // code-generation target) and EShMsgDefault, i.e. no SPIR-V rules.
        // On success returns the linked vertex stage's output names when
        // reflect_outputs is set (used for transform-feedback proof).
        std::expected<std::vector<std::string>, std::string> validate_program(
            std::span<const StageSource> stages, const std::string &context, bool reflect_outputs) {
            std::vector<std::unique_ptr<glslang::TShader>> shaders;
            shaders.reserve(stages.size());
            for (const auto &stage : stages) {
                auto shader = std::make_unique<glslang::TShader>(stage.stage);
                const char *text = stage.source.data();
                shader->setStrings(&text, 1);
                shader->setEnvInput(glslang::EShSourceGlsl, stage.stage, glslang::EShClientNone, 0);
                shader->setEnvClient(
                    glslang::EShClientNone, static_cast<glslang::EShTargetClientVersion>(0));
                shader->setEnvTarget(
                    glslang::EShTargetNone, static_cast<glslang::EShTargetLanguageVersion>(0));
                if (!shader->parse(
                        GetDefaultResources(), 300, ENoProfile, false, false, EShMsgDefault)) {
                    return std::unexpected(
                        context + ", stage " + std::string(stage_name(stage.stage)) + ", profile " +
                        profile_of(stage.source) + ": " + trimmed(shader->getInfoLog()));
                }
                shaders.push_back(std::move(shader));
            }
            // Declared after the shaders so the program is destroyed (and
            // unlinked from them) first.
            glslang::TProgram program;
            for (const auto &shader : shaders) program.addShader(shader.get());
            if (!program.link(EShMsgDefault)) {
                std::string stages_text;
                for (const auto &stage : stages) {
                    if (!stages_text.empty()) stages_text += '+';
                    stages_text += stage_name(stage.stage);
                }
                return std::unexpected(
                    context + ", link " + stages_text + ": " + trimmed(program.getInfoLog()));
            }
            std::vector<std::string> outputs;
            if (reflect_outputs) {
                // Enumerate the linked vertex stage's output symbols from its
                // linker objects; final-stage pipe outputs omit vertex-only
                // varyings when the fragment stage is inert.
                const glslang::TIntermediate *vertIntermediate =
                    program.getIntermediate(EShLangVertex);
                if (!vertIntermediate) {
                    return std::unexpected(
                        context + ", transform-feedback proof: no vertex intermediate after link");
                }
                const glslang::TIntermAggregate *linkerObjects =
                    vertIntermediate->findLinkerObjects();
                if (linkerObjects) {
                    for (const auto *node : linkerObjects->getSequence()) {
                        const glslang::TIntermSymbol *sym = node->getAsSymbolNode();
                        if (sym && sym->getQualifier().storage == glslang::EvqVaryingOut) {
                            outputs.push_back(sym->getName().c_str());
                        }
                    }
                }
            }
            return outputs;
        }

        std::string_view base_name(std::string_view name) noexcept {
            const auto array = name.find('[');
            return array == std::string_view::npos ? name : name.substr(0, array);
        }

        bool varying_present(const std::vector<std::string> &outputs, std::string_view want) {
            const auto wanted = base_name(want);
            return std::ranges::any_of(outputs, [&](const std::string &output) {
                const auto reflected = base_name(output);
                return reflected == wanted || reflected.starts_with(std::string(wanted) + ".") ||
                       wanted.starts_with(std::string(reflected) + ".");
            });
        }
    }  // namespace

    std::expected<OfflineReport, std::string> validate_offline(
        const shader::Package &package, Route route) {
        const GlslangProcess process;
        if (!process.ready()) return std::unexpected("glslang: InitializeProcess failed");
        OfflineReport report;
        for (std::size_t index = 0; index < package.passes.size(); ++index) {
            const auto &pass = package.passes[index];
            // Production preparation never compiles CPU-only passes.
            if (!pass.cpu.empty()) continue;
            if (!pass.kernel.empty()) {
                const auto descriptor = shader::kernel_descriptor(package, pass);
                // The portable SLIBS pair is always checked, in every route.
                const std::string slibs_fragment =
                    compute::detail::kernel_source(descriptor, compute::Backend::Slibs, false);
                if (auto checked = validate_program(
                        std::array{
                            StageSource{EShLangVertex, compute::detail::slibs_vertex_source()},
                            StageSource{EShLangFragment, slibs_fragment}},
                        base_context(pass, index, "slibs"),
                        false);
                    !checked) {
                    return std::unexpected(checked.error());
                }
                ++report.slibs_kernels;
                if (route == Route::Slibs) continue;
                // Full native wrapper, not the validation-only stub.
                const std::string native_source =
                    compute::detail::kernel_source(descriptor, compute::Backend::Native, false);
                auto checked =
                    validate_program(std::array{StageSource{EShLangCompute, native_source}},
                        base_context(pass, index, "native"),
                        false);
                if (checked) {
                    ++report.native_kernels;
                } else if (route == Route::Native) {
                    return std::unexpected(checked.error());
                } else {
                    // Auto mirrors the runtime backend fallback: SLIBS
                    // already passed above, so report the native failure
                    // explicitly without rejecting the package.
                    report.notes.push_back(checked.error() +
                                           " [auto: native route unavailable; portable SLIBS "
                                           "route passed]");
                }
                continue;
            }
            const auto sources = shader::raster_sources(package, pass);
            const std::string context = base_context(pass, index, "raster");
            auto checked = validate_program(std::array{StageSource{EShLangVertex, sources.vertex},
                                                StageSource{EShLangFragment, sources.fragment}},
                context,
                pass.transform_feedback);
            if (!checked) return std::unexpected(checked.error());
            ++report.raster_programs;
            if (pass.transform_feedback) {
                // The inert fragment consumes nothing; proof is that every
                // manifest varying survives as a glslang linked vertex
                // output. This proves no device reflection, binding or
                // allocation behaviour.
                for (const auto &varying : pass.varyings) {
                    if (!varying_present(*checked, varying)) {
                        return std::unexpected(context + ", transform-feedback: varying '" +
                                               varying +
                                               "' not present among glslang linked vertex outputs "
                                               "(offline semantic proof only; no device "
                                               "reflection or allocation proof)");
                    }
                }
                ++report.feedback_proofs;
            }
        }
        return report;
    }
}  // namespace hyprimate::sdk

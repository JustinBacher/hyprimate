// Offline glslang semantic validation, SPIR-V emission and capability
// findings: production-generated sources only, no EGL/GLES context, no
// effect execution.
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <SPIRV/GlslangToSpv.h>
#include <SPIRV/Logger.h>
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

        // The ESSL version number when the source declares an ES profile
        // ("#version NNN es"); nullopt otherwise.
        std::optional<unsigned> es_version_of(std::string_view source) {
            const auto at = source.find("#version");
            if (at == std::string_view::npos) return std::nullopt;
            std::size_t cursor = at + 8;  // strlen("#version")
            while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == '\t'))
                ++cursor;
            unsigned version = 0;
            bool digits = false;
            while (cursor < source.size() && source[cursor] >= '0' && source[cursor] <= '9') {
                version = version * 10 + static_cast<unsigned>(source[cursor] - '0');
                digits = true;
                ++cursor;
            }
            if (!digits) return std::nullopt;
            while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == '\t'))
                ++cursor;
            if (source.compare(cursor, 2, "es") != 0) return std::nullopt;
            return version;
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

        EShLanguage stage_language(OfflineStage::Language language) noexcept {
            switch (language) {
                case OfflineStage::Language::Vertex:
                    return EShLangVertex;
                case OfflineStage::Language::Fragment:
                    return EShLangFragment;
                case OfflineStage::Language::Compute:
                    return EShLangCompute;
            }
            return EShLangVertex;
        }

        // Shared diagnostic context: package pass, phase and route. Stage
        // and profile are appended per shader below.
        std::string base_context(
            const shader::Pass &pass, std::size_t index, std::string_view route) {
            return "pass '" + pass.name + "' (#" + std::to_string(index) + ", phase " +
                   std::string(phase_name(pass.phase)) + ", route " + std::string(route) + ")";
        }

        // Diagnostic context for the SPIR-V and capability steps, which see
        // stage provenance rather than the package pass object.
        std::string stage_context(const OfflineStage &stage) {
            return "pass '" + stage.pass + "' (#" + std::to_string(stage.pass_index) + ", route " +
                   stage.route + ")";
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
                const glslang::TIntermediate *vert_intermediate =
                    program.getIntermediate(EShLangVertex);
                if (!vert_intermediate) {
                    return std::unexpected(
                        context + ", transform-feedback proof: no vertex intermediate after link");
                }
                const glslang::TIntermAggregate *linker_objects =
                    vert_intermediate->findLinkerObjects();
                if (linker_objects) {
                    for (const auto *node : linker_objects->getSequence()) {
                        const glslang::TIntermSymbol *sym = node->getAsSymbolNode();
                        if (sym && sym->getQualifier().storage == glslang::EvqVaryingOut) {
                            outputs.push_back(sym->getName().c_str());
                        }
                    }
                }
            }
            return outputs;
        }

        // Feature findings accumulated from one stage's parsed AST.
        struct FeatureScan {
            bool gl_vertex_id = false;
            bool texel_fetch = false;
            bool texture_size = false;
            bool uint_used = false;
            bool bitwise = false;
            bool texture_3d = false;
            bool flat_varying = false;
            std::set<std::string> fragment_outputs;
        };

        // AST scan over the parsed representation: builtin symbols, operator
        // codes and types -- never a token scan of the source text.
        class FeatureTraverser : public glslang::TIntermTraverser {
          public:
            FeatureTraverser(FeatureScan &scan, bool fragment)
                : glslang::TIntermTraverser(true, false, false, false, true),
                  scan(scan),
                  fragment(fragment) {
            }

            void visitSymbol(glslang::TIntermSymbol *symbol) override {
                if (symbol->getName() == "gl_VertexID") scan.gl_vertex_id = true;
                check_type(symbol->getType());
                const auto &qualifier = symbol->getQualifier();
                if ((qualifier.storage == glslang::EvqVaryingIn ||
                        qualifier.storage == glslang::EvqVaryingOut) &&
                    qualifier.flat)
                    scan.flat_varying = true;
                if (fragment && qualifier.storage == glslang::EvqVaryingOut)
                    scan.fragment_outputs.insert(symbol->getName().c_str());
            }

            void visitConstantUnion(glslang::TIntermConstantUnion *node) override {
                check_type(node->getType());
            }

            // Returning true keeps the traversal descending into children.
            bool visitBinary(glslang::TVisit, glslang::TIntermBinary *node) override {
                return inspect(node);
            }
            bool visitUnary(glslang::TVisit, glslang::TIntermUnary *node) override {
                return inspect(node);
            }
            bool visitAggregate(glslang::TVisit, glslang::TIntermAggregate *node) override {
                return inspect(node);
            }
            bool visitSelection(glslang::TVisit, glslang::TIntermSelection *node) override {
                check_type(node->getType());
                return true;
            }
            bool visitLoop(glslang::TVisit, glslang::TIntermLoop *) override {
                return true;
            }
            bool visitBranch(glslang::TVisit, glslang::TIntermBranch *) override {
                return true;
            }
            bool visitSwitch(glslang::TVisit, glslang::TIntermSwitch *) override {
                return true;
            }
            bool visitVariableDecl(glslang::TVisit, glslang::TIntermVariableDecl *) override {
                // Declaration symbols are visited through includeDeclSymbol.
                return true;
            }

          private:
            bool inspect(const glslang::TIntermOperator *node) {
                check_op(node->getOp());
                check_type(node->getType());
                return true;
            }

            void check_op(glslang::TOperator op) {
                switch (op) {
                    case glslang::EOpTextureFetch:
                    case glslang::EOpTextureFetchOffset:
                        scan.texel_fetch = true;
                        break;
                    case glslang::EOpTextureQuerySize:
                        scan.texture_size = true;
                        break;
                    case glslang::EOpAnd:
                    case glslang::EOpInclusiveOr:
                    case glslang::EOpExclusiveOr:
                    case glslang::EOpBitwiseNot:
                    case glslang::EOpAndAssign:
                    case glslang::EOpInclusiveOrAssign:
                    case glslang::EOpExclusiveOrAssign:
                    case glslang::EOpLeftShift:
                    case glslang::EOpRightShift:
                    case glslang::EOpLeftShiftAssign:
                    case glslang::EOpRightShiftAssign:
                        scan.bitwise = true;
                        break;
                    default:
                        break;
                }
            }

            void check_type(const glslang::TType &type) {
                if (type.getBasicType() == glslang::EbtUint) scan.uint_used = true;
                if (type.getBasicType() == glslang::EbtSampler &&
                    type.getSampler().dim == glslang::Esd3D)
                    scan.texture_3d = true;
            }

            FeatureScan &scan;
            bool fragment;
        };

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

        // One program group of the validate_offline traversal: the stages
        // compiled and linked together, with per-stage provenance.
        struct Unit {
            const shader::Pass *pass;
            std::size_t index = 0;
            std::string_view route;
            std::vector<std::string> sources;  // owned generated sources
            std::vector<EShLanguage> languages;
            std::vector<std::string> origins;
        };

        std::vector<StageSource> stage_views(const Unit &unit) {
            std::vector<StageSource> stages;
            stages.reserve(unit.sources.size());
            for (std::size_t i = 0; i < unit.sources.size(); ++i)
                stages.push_back(StageSource{unit.languages[i], unit.sources[i]});
            return stages;
        }

        // The traversal validate_offline drives, shared with the SPIR-V and
        // capability steps so all three see exactly the same sources.
        std::vector<Unit> collect_units(const shader::Package &package, Route route) {
            std::vector<Unit> units;
            for (std::size_t index = 0; index < package.passes.size(); ++index) {
                const auto &pass = package.passes[index];
                // Production preparation never compiles CPU-only passes.
                if (!pass.cpu.empty()) continue;
                if (!pass.kernel.empty()) {
                    const auto descriptor = shader::kernel_descriptor(package, pass);
                    Unit slibs;
                    slibs.pass = &pass;
                    slibs.index = index;
                    slibs.route = "slibs";
                    slibs.sources.reserve(2);
                    slibs.sources.push_back(std::string(compute::detail::slibs_vertex_source()));
                    slibs.sources.push_back(
                        compute::detail::kernel_source(descriptor, compute::Backend::Slibs, false));
                    slibs.languages = {EShLangVertex, EShLangFragment};
                    slibs.origins = {"generated slibs vertex",
                        "slibs kernel wrapper over the manifest kernel body"};

                    units.push_back(std::move(slibs));
                    if (route == Route::Slibs) continue;
                    Unit native;
                    native.pass = &pass;
                    native.index = index;
                    native.route = "native";
                    native.sources.reserve(1);
                    native.sources.push_back(compute::detail::kernel_source(
                        descriptor, compute::Backend::Native, false));
                    native.languages = {EShLangCompute};
                    native.origins = {"native kernel wrapper over the manifest kernel body"};

                    units.push_back(std::move(native));
                    continue;
                }
                const auto sources = shader::raster_sources(package, pass);
                Unit raster;
                raster.pass = &pass;
                raster.index = index;
                raster.route = "raster";
                raster.sources.reserve(2);
                raster.sources.push_back(std::move(sources.vertex));
                raster.sources.push_back(std::move(sources.fragment));
                raster.languages = {EShLangVertex, EShLangFragment};
                raster.origins = {pass.vertex.ends_with(shader::default_vertex())
                                      ? "generated default vertex"
                                      : "manifest vertex body",
                    pass.transform_feedback ? "generated inert fragment"
                                            : (pass.fragment.empty() ? "generated fragment prelude"
                                                                     : "manifest fragment body")};

                units.push_back(std::move(raster));
            }
            return units;
        }
    }  // namespace

    std::expected<OfflineReport, std::string> validate_offline(
        const shader::Package &package, Route route) {
        const GlslangProcess process;
        if (!process.ready()) return std::unexpected("glslang: InitializeProcess failed");
        OfflineReport report;
        for (const auto &unit : collect_units(package, route)) {
            const std::string context = base_context(*unit.pass, unit.index, unit.route);
            const auto stages = stage_views(unit);
            if (unit.route == "slibs") {
                // The portable SLIBS pair is always checked, in every route.
                if (auto checked = validate_program(stages, context, false); !checked)
                    return std::unexpected(checked.error());
                ++report.slibs_kernels;
            } else if (unit.route == "native") {
                // Full native wrapper, not the validation-only stub.
                if (auto checked = validate_program(stages, context, false); checked) {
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
            } else {
                auto checked = validate_program(stages, context, unit.pass->transform_feedback);
                if (!checked) return std::unexpected(checked.error());
                ++report.raster_programs;
                if (unit.pass->transform_feedback) {
                    // The inert fragment consumes nothing; proof is that every
                    // manifest varying survives as a glslang linked vertex
                    // output. This proves no device reflection, binding or
                    // allocation behaviour.
                    for (const auto &varying : unit.pass->varyings) {
                        if (!varying_present(*checked, varying)) {
                            return std::unexpected(
                                context + ", transform-feedback: varying '" + varying +
                                "' not present among glslang linked vertex outputs "
                                "(offline semantic proof only; no device "
                                "reflection or allocation proof)");
                        }
                    }
                    ++report.feedback_proofs;
                }
            }
        }
        return report;
    }

    std::vector<OfflineStage> offline_stages(const shader::Package &package, Route route) {
        std::vector<OfflineStage> stages;
        for (const auto &unit : collect_units(package, route)) {
            for (std::size_t i = 0; i < unit.sources.size(); ++i) {
                OfflineStage stage;
                stage.language = unit.languages[i] == EShLangVertex ? OfflineStage::Language::Vertex
                                 : unit.languages[i] == EShLangFragment
                                     ? OfflineStage::Language::Fragment
                                     : OfflineStage::Language::Compute;
                stage.route = std::string(unit.route);
                stage.source = unit.sources[i];
                stage.pass = unit.pass->name;
                stage.pass_index = unit.index;
                stage.origin = unit.origins[i];

                stage.transform_feedback = unit.route == "raster" && unit.pass->transform_feedback;
                stages.push_back(std::move(stage));
            }
        }
        return stages;
    }

    std::expected<std::vector<OfflineSpirvStage>, std::string> compile_offline_spirv(
        std::span<const OfflineStage> stages) {
        const GlslangProcess process;
        if (!process.ready()) return std::unexpected("glslang: InitializeProcess failed");
        std::vector<OfflineSpirvStage> results;
        results.reserve(stages.size());
        for (const auto &stage : stages) {
            OfflineSpirvStage result;
            const auto version = es_version_of(stage.source);
            // The pinned glslang rejects ES profiles below 310 for SPIR-V
            // targets; report the rule instead of inventing a target.
            if (version && *version < 310) {
                result.unsupported =
                    "glslang: SPIR-V targets require ESSL 310 or higher "
                    "(source is ESSL " +
                    std::to_string(*version) + ")";
            } else {
                const EShLanguage language = stage_language(stage.language);
                auto shader = std::make_unique<glslang::TShader>(language);
                const char *text = stage.source.data();
                shader->setStrings(&text, 1);
                shader->setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientNone, 0);
                shader->setEnvClient(
                    glslang::EShClientNone, static_cast<glslang::EShTargetClientVersion>(0));
                shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
                const std::string context = stage_context(stage) + ", stage " +
                                            std::string(stage_name(language)) + ", profile " +
                                            profile_of(stage.source);
                if (!shader->parse(
                        GetDefaultResources(), 300, ENoProfile, false, false, EShMsgDefault)) {
                    result.unsupported = context + ": " + trimmed(shader->getInfoLog());
                } else {
                    glslang::TProgram program;
                    program.addShader(shader.get());
                    if (!program.link(EShMsgDefault)) {
                        result.unsupported = context + ", link: " + trimmed(program.getInfoLog());
                    } else {
                        const glslang::TIntermediate *intermediate =
                            program.getIntermediate(language);
                        if (!intermediate) {
                            result.unsupported = context + ": no intermediate after link";
                        } else {
                            spv::SpvBuildLogger logger;
                            glslang::GlslangToSpv(*intermediate, result.words, &logger);
                            if (result.words.empty())
                                result.unsupported = context +
                                                     ": SPIR-V emission produced no module: " +
                                                     trimmed(logger.getAllMessages().c_str());
                        }
                    }
                }
            }
            results.push_back(std::move(result));
        }
        return results;
    }

    std::vector<OfflineCapabilities> offline_capabilities(std::span<const OfflineStage> stages) {
        std::vector<OfflineCapabilities> results;
        results.reserve(stages.size());
        const GlslangProcess process;
        const bool ready = process.ready();
        for (const auto &stage : stages) {
            OfflineCapabilities capabilities;
            if (!ready) {
                capabilities.error = "glslang: InitializeProcess failed";
                results.push_back(std::move(capabilities));
                continue;
            }
            const EShLanguage language = stage_language(stage.language);
            auto shader = std::make_unique<glslang::TShader>(language);
            const char *text = stage.source.data();
            shader->setStrings(&text, 1);
            shader->setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientNone, 0);
            shader->setEnvClient(
                glslang::EShClientNone, static_cast<glslang::EShTargetClientVersion>(0));
            shader->setEnvTarget(
                glslang::EShTargetNone, static_cast<glslang::EShTargetLanguageVersion>(0));
            const std::string context = stage_context(stage) + ", stage " +
                                        std::string(stage_name(language)) + ", profile " +
                                        profile_of(stage.source);
            if (!shader->parse(
                    GetDefaultResources(), 300, ENoProfile, false, false, EShMsgDefault)) {
                capabilities.error = context + ": " + trimmed(shader->getInfoLog());
                results.push_back(std::move(capabilities));
                continue;
            }
            glslang::TProgram program;
            program.addShader(shader.get());
            if (!program.link(EShMsgDefault)) {
                capabilities.error = context + ", link: " + trimmed(program.getInfoLog());
                results.push_back(std::move(capabilities));
                continue;
            }
            const glslang::TIntermediate *intermediate = program.getIntermediate(language);
            if (!intermediate) {
                capabilities.error = context + ": no intermediate after link";
                results.push_back(std::move(capabilities));
                continue;
            }
            FeatureScan scan;
            FeatureTraverser traverser(scan, stage.language == OfflineStage::Language::Fragment);
            if (auto *root = intermediate->getTreeRoot()) root->traverse(&traverser);
            std::vector<std::string> features;
            if (stage.language == OfflineStage::Language::Compute) features.push_back("compute");
            if (scan.gl_vertex_id) features.push_back("gl_vertex_id");
            if (scan.texel_fetch) features.push_back("texel_fetch");
            if (scan.texture_size) features.push_back("texture_size");
            if (scan.uint_used) features.push_back("uint");
            if (scan.bitwise) features.push_back("bitwise");
            if (scan.fragment_outputs.size() > 1) features.push_back("mrt");
            if (scan.texture_3d) features.push_back("texture_3d");
            if (scan.flat_varying) features.push_back("flat_varying");
            if (stage.transform_feedback) features.push_back("transform_feedback");
            std::sort(features.begin(), features.end());
            capabilities.features = std::move(features);
            results.push_back(std::move(capabilities));
        }
        return results;
    }
}  // namespace hyprimate::sdk
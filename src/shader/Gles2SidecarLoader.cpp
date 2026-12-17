#include <utility>

#include <dlfcn.h>

#include "shader/Gles2SidecarLoader.hpp"

namespace hyprimate::shader {
    namespace {
        using AbiVersionFn = std::int32_t (*)(void);
        using TranslateFn = std::int32_t (*)(
            const hyprimate_gles2_request *, hyprimate_gles2_result *);
        using TranslateSourcesFn = std::int32_t (*)(const hyprimate_gles2_source_request *,
            hyprimate_gles2_result *,
            hyprimate_gles2_result *);
        using ResultDestroyFn = void (*)(hyprimate_gles2_result *);

        [[nodiscard]] std::string resolve_default_path() {
            Dl_info info{};
            if (dladdr(reinterpret_cast<const void *>(&resolve_default_path), &info) == 0 ||
                !info.dli_fname)
                return {};
            std::string directory{info.dli_fname};
            const auto slash = directory.find_last_of('/');
            if (slash == std::string::npos) return {};
            directory.erase(slash);
            directory += "/libhyprimate-gles2-compat.so";
            return directory;
        }

        [[nodiscard]] Gles2SidecarOutcome load_failure(
            Gles2SidecarStatus status, std::string reason) {
            Gles2SidecarOutcome outcome;
            outcome.status = status;
            outcome.reason = std::move(reason);
            return outcome;
        }

        // Deep-copies one ABI result into a loader outcome. The sidecar owns the
        // result's heap; the caller destroys it after this returns.
        [[nodiscard]] Gles2SidecarOutcome outcome_from_result(
            const hyprimate_gles2_result &abi_result) {
            Gles2SidecarOutcome outcome;
            if (abi_result.status == HYPRIMATE_GLES2_RESULT_ADMITTED) {
                outcome.status = Gles2SidecarStatus::Admitted;
                if (abi_result.source) outcome.source = abi_result.source;
                outcome.required_extensions.reserve(abi_result.extension_count);
                for (std::uint32_t index = 0; index < abi_result.extension_count; ++index)
                    if (abi_result.required_extensions[index])
                        outcome.required_extensions.emplace_back(
                            abi_result.required_extensions[index]);
                outcome.bindings.reserve(abi_result.binding_count);
                for (std::uint32_t index = 0; index < abi_result.binding_count; ++index) {
                    const auto &record = abi_result.bindings[index];
                    outcome.bindings.push_back(Gles2SidecarBinding{
                        .kind = static_cast<Gles2SidecarBindingKind>(record.kind),
                        .name = record.name ? record.name : "",
                        .source = record.source ? record.source : "",
                        .location = record.location,
                        .descriptor_set = record.descriptor_set,
                        .binding = record.binding,
                        .scalar_type = record.scalar_type,
                        .role = record.role,
                        .components = record.components,
                        .columns = record.columns,
                        .array_size = record.array_size,
                    });
                }
            } else {
                outcome.status = Gles2SidecarStatus::Declined;
                if (abi_result.decline_reason) outcome.reason = abi_result.decline_reason;
            }
            return outcome;
        }
    }  // namespace

    // One successfully loaded sidecar. The destructor closes the handle;
    // outcomes handed to callers are deep copies, so nothing dangles.
    struct Gles2SidecarLoader::Abi {
        void *handle = nullptr;
        AbiVersionFn abi_version = nullptr;
        TranslateFn translate = nullptr;
        TranslateSourcesFn translate_sources = nullptr;
        ResultDestroyFn destroy = nullptr;
        ~Abi() {
            if (handle) dlclose(handle);
        }
    };

    Gles2SidecarLoader::Gles2SidecarLoader(std::string path, std::int32_t expected_abi)
        : path_(path.empty() ? resolve_default_path() : std::move(path)),
          expected_abi_(expected_abi) {
    }

    Gles2SidecarLoader::~Gles2SidecarLoader() {
        delete abi_;
    }

    void Gles2SidecarLoader::translate_impl() {
        if (path_.empty()) {
            cached_load_failure_ = load_failure(Gles2SidecarStatus::LibraryAbsent,
                "cannot resolve the sidecar path next to hyprimate.so");
            return;
        }
        void *handle = dlopen(path_.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            const char *error = dlerror();
            cached_load_failure_ = load_failure(Gles2SidecarStatus::LibraryAbsent,
                std::string{"cannot open sidecar '"} + path_ +
                    "': " + (error ? error : "unknown error"));
            return;
        }
        auto *abi = new (std::nothrow) Abi;
        if (!abi) {
            dlclose(handle);
            cached_load_failure_ =
                load_failure(Gles2SidecarStatus::LibraryAbsent, "sidecar allocation failed");
            return;
        }
        abi->handle = handle;
        abi->abi_version =
            reinterpret_cast<AbiVersionFn>(dlsym(handle, "hyprimate_gles2_abi_version"));
        abi->translate = reinterpret_cast<TranslateFn>(dlsym(handle, "hyprimate_gles2_translate"));
        abi->translate_sources = reinterpret_cast<TranslateSourcesFn>(
            dlsym(handle, "hyprimate_gles2_translate_sources"));
        abi->destroy =
            reinterpret_cast<ResultDestroyFn>(dlsym(handle, "hyprimate_gles2_result_destroy"));
        if (!abi->abi_version || !abi->translate || !abi->translate_sources || !abi->destroy) {
            const std::string missing =
                !abi->abi_version ? "hyprimate_gles2_abi_version"
                                  : (!abi->translate ? "hyprimate_gles2_translate"
                                                     : (!abi->translate_sources
                                                               ? "hyprimate_gles2_translate_sources"
                                                               : "hyprimate_gles2_result_destroy"));
            delete abi;
            cached_load_failure_ = load_failure(Gles2SidecarStatus::SymbolMissing,
                "sidecar '" + path_ + "' does not export " + missing);
            return;
        }
        const std::int32_t reported = abi->abi_version();
        if (reported != expected_abi_) {
            delete abi;
            cached_load_failure_ = load_failure(Gles2SidecarStatus::AbiMismatch,
                "sidecar '" + path_ + "' reports ABI version " + std::to_string(reported) +
                    ", host requires " + std::to_string(expected_abi_));
            return;
        }
        abi_ = abi;
    }

    Gles2SidecarOutcome Gles2SidecarLoader::translate(const Gles2SidecarRequest &request) {
        std::call_once(load_once_, [this] { translate_impl(); });
        if (!abi_) return cached_load_failure_;
        try {
            const std::string pass(request.pass);
            const std::string source(request.source);
            hyprimate_gles2_request abi_request{};
            abi_request.struct_size = sizeof(abi_request);
            abi_request.abi_version = HYPRIMATE_GLES2_ABI_VERSION;
            abi_request.spirv = request.spirv.data();
            abi_request.spirv_word_count = static_cast<std::uint32_t>(request.spirv.size());
            abi_request.stage = static_cast<std::int32_t>(request.stage);
            abi_request.pass = pass.c_str();
            abi_request.source = source.c_str();
            abi_request.is_es = request.is_es ? 1 : 0;
            abi_request.major_version = request.major_version;
            abi_request.minor_version = request.minor_version;
            abi_request.fragment_highp_float = request.fragment_highp_float ? 1 : 0;
            abi_request.vertex_uint32_prelude_supported =
                request.vertex_uint32_prelude_supported ? 1 : 0;
            abi_request.fragment_uint32_prelude_supported =
                request.fragment_uint32_prelude_supported ? 1 : 0;
            abi_request.standard_derivatives_available =
                request.standard_derivatives_available ? 1 : 0;
            abi_request.shader_texture_lod_available = request.shader_texture_lod_available ? 1 : 0;
            abi_request.draw_buffers_available = request.draw_buffers_available ? 1 : 0;

            hyprimate_gles2_result abi_result{};
            abi_result.struct_size = sizeof(abi_result);
            const std::int32_t status = abi_->translate(&abi_request, &abi_result);
            if (status != HYPRIMATE_GLES2_OK) {
                abi_->destroy(&abi_result);
                return load_failure(Gles2SidecarStatus::CallFailed,
                    "hyprimate_gles2_translate returned " + std::to_string(status));
            }

            Gles2SidecarOutcome outcome = outcome_from_result(abi_result);
            abi_->destroy(&abi_result);
            return outcome;
        } catch (...) {
            return load_failure(
                Gles2SidecarStatus::CallFailed, "sidecar translation failed in the host loader");
        }
    }

    std::pair<Gles2SidecarOutcome, Gles2SidecarOutcome> Gles2SidecarLoader::translate_sources(
        const Gles2SidecarSourceRequest &request) {
        std::call_once(load_once_, [this] { translate_impl(); });
        if (!abi_) return {cached_load_failure_, cached_load_failure_};
        if (!std::in_range<std::uint32_t>(request.vertex_source.size()) ||
            !std::in_range<std::uint32_t>(request.fragment_source.size()))
            return {load_failure(
                        Gles2SidecarStatus::CallFailed, "GLES2 source pair exceeds ABI length"),
                load_failure(
                    Gles2SidecarStatus::CallFailed, "GLES2 source pair exceeds ABI length")};
        if (request.volume_atlases.size() > HYPRIMATE_GLES2_MAX_VOLUME_ATLASES) {
            const auto failure = load_failure(Gles2SidecarStatus::CallFailed,
                "volume atlas count " + std::to_string(request.volume_atlases.size()) +
                    " exceeds ABI maximum " + std::to_string(HYPRIMATE_GLES2_MAX_VOLUME_ATLASES));
            return {failure, failure};
        }

        // Only stage labels need NUL termination; the ABI borrows the source views by length.
        const std::string pass(request.pass);
        const std::string vertex_label(request.vertex_label);
        const std::string fragment_label(request.fragment_label);

        std::vector<std::string> volume_names;
        std::vector<hyprimate_gles2_volume_binding> volume_bindings;
        volume_names.reserve(request.volume_atlases.size());
        volume_bindings.reserve(request.volume_atlases.size());
        for (const auto &binding : request.volume_atlases) {
            volume_names.emplace_back(binding.sampler_name);
            hyprimate_gles2_volume_binding record{};
            record.sampler_name = volume_names.back().c_str();
            record.width = binding.volume.width;
            record.height = binding.volume.height;
            record.depth = binding.volume.depth;
            record.filter = static_cast<std::uint8_t>(binding.volume.filter);
            record.wrap_x = static_cast<std::uint8_t>(binding.volume.wrap[0]);
            record.wrap_y = static_cast<std::uint8_t>(binding.volume.wrap[1]);
            record.wrap_z = static_cast<std::uint8_t>(binding.volume.wrap[2]);
            record.mipmapped = binding.volume.mipmapped ? 1 : 0;
            record.tiles_per_row = binding.layout.tiles_per_row;
            record.tiles_per_column = binding.layout.tiles_per_column;
            record.tiles = binding.layout.tiles;
            record.atlas_width = binding.layout.atlas_width;
            record.atlas_height = binding.layout.atlas_height;
            volume_bindings.push_back(record);
        }

        hyprimate_gles2_source_request abi_request{};
        abi_request.struct_size = sizeof(abi_request);
        abi_request.abi_version = HYPRIMATE_GLES2_ABI_VERSION;
        abi_request.vertex_source =
            request.vertex_source.empty() ? "" : request.vertex_source.data();
        abi_request.vertex_length = static_cast<std::uint32_t>(request.vertex_source.size());
        abi_request.fragment_source =
            request.fragment_source.empty() ? "" : request.fragment_source.data();
        abi_request.fragment_length = static_cast<std::uint32_t>(request.fragment_source.size());
        abi_request.pass = pass.c_str();
        abi_request.vertex_label = vertex_label.c_str();
        abi_request.fragment_label = fragment_label.c_str();
        abi_request.is_es = request.is_es ? 1 : 0;
        abi_request.major_version = request.major_version;
        abi_request.minor_version = request.minor_version;
        abi_request.fragment_highp_float = request.fragment_highp_float ? 1 : 0;
        abi_request.vertex_uint32_prelude_supported =
            request.vertex_uint32_prelude_supported ? 1 : 0;
        abi_request.fragment_uint32_prelude_supported =
            request.fragment_uint32_prelude_supported ? 1 : 0;
        abi_request.standard_derivatives_available = request.standard_derivatives_available ? 1 : 0;
        abi_request.shader_texture_lod_available = request.shader_texture_lod_available ? 1 : 0;
        abi_request.draw_buffers_available = request.draw_buffers_available ? 1 : 0;
        abi_request.volume_atlases = volume_bindings.empty() ? nullptr : volume_bindings.data();
        abi_request.volume_atlas_count = static_cast<std::uint32_t>(volume_bindings.size());

        hyprimate_gles2_result vertex_result{};
        vertex_result.struct_size = sizeof(vertex_result);
        hyprimate_gles2_result fragment_result{};
        fragment_result.struct_size = sizeof(fragment_result);

        try {
            const std::int32_t status =
                abi_->translate_sources(&abi_request, &vertex_result, &fragment_result);
            if (status != HYPRIMATE_GLES2_OK) {
                abi_->destroy(&vertex_result);
                abi_->destroy(&fragment_result);
                const auto failure = load_failure(Gles2SidecarStatus::CallFailed,
                    "hyprimate_gles2_translate_sources returned " + std::to_string(status));
                return {failure, failure};
            }
            auto vertex = outcome_from_result(vertex_result);
            auto fragment = outcome_from_result(fragment_result);
            abi_->destroy(&vertex_result);
            abi_->destroy(&fragment_result);
            return {std::move(vertex), std::move(fragment)};
        } catch (...) {
            // Parsing or the call threw: release whatever the sidecar allocated
            // so neither result leaks, and report a uniform failure for the pair.
            abi_->destroy(&vertex_result);
            abi_->destroy(&fragment_result);
            const auto failure = load_failure(
                Gles2SidecarStatus::CallFailed, "sidecar translation failed in the host loader");
            return {failure, failure};
        }
    }

    Gles2SidecarLoader &default_gles2_sidecar_loader() {
        static Gles2SidecarLoader loader;
        return loader;
    }

    Gles2SidecarOutcome translate_gles2_via_sidecar(const Gles2SidecarRequest &request) {
        return default_gles2_sidecar_loader().translate(request);
    }

    std::pair<Gles2SidecarOutcome, Gles2SidecarOutcome> translate_gles2_sources_via_sidecar(
        const Gles2SidecarSourceRequest &request) {
        return default_gles2_sidecar_loader().translate_sources(request);
    }
}  // namespace hyprimate::shader
#include <expected>
#include <memory>
#include <utility>

#include <dlfcn.h>

#include "gl/Gles2SidecarLoader.hpp"

namespace hyprimate::shader {
    namespace {
        using AbiVersionFn = std::int32_t (*)(void);
        using TranslateFn = std::int32_t (*)(
            const hyprimate_gles2_request *, hyprimate_gles2_result *);
        using TranslateSourcesFn = std::int32_t (*)(const hyprimate_gles2_source_request *,
            hyprimate_gles2_result *,
            hyprimate_gles2_result *);
        using TranslateMrtSourcesFn = std::int32_t (*)(
            const hyprimate_gles2_source_request *, hyprimate_gles2_mrt_result *);
        using ResultDestroyFn = void (*)(hyprimate_gles2_result *);
        using MrtResultDestroyFn = void (*)(hyprimate_gles2_mrt_result *);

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
                        .descriptor_set = static_cast<std::uint32_t>(record.descriptor_set),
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

        // One source request marshalled into its ABI record. Every borrowed
        // string the ABI needs NUL-terminated or array-backed is owned by the
        // struct; the ABI request borrows from it. The volume-name strings are
        // reserved to exact capacity before any record points at one, so no
        // vector reallocation can dangle a borrowed sampler name.
        struct MarshalledSourceRequest {
            std::string pass;
            std::string vertex_label;
            std::string fragment_label;
            std::vector<std::string> volume_names;
            std::vector<hyprimate_gles2_volume_binding> volume_bindings;
            std::vector<std::string> packed_names;
            std::vector<hyprimate_gles2_packed_field_binding> packed_bindings;
            hyprimate_gles2_source_request abi_request{};
        };

        // The ABI request borrows c_str() pointers into the owning strings, so
        // the record must stay at one address: SSO pointers would dangle if it
        // were moved.
        [[nodiscard]] std::expected<std::unique_ptr<MarshalledSourceRequest>, std::string>
        marshal_source_request(const Gles2SidecarSourceRequest &request) {
            if (!std::in_range<std::uint32_t>(request.vertex_source.size()) ||
                !std::in_range<std::uint32_t>(request.fragment_source.size()))
                return std::unexpected("GLES2 source pair exceeds ABI length");
            if (request.volume_atlases.size() > HYPRIMATE_GLES2_MAX_VOLUME_ATLASES)
                return std::unexpected(
                    "volume atlas count " + std::to_string(request.volume_atlases.size()) +
                    " exceeds ABI maximum " + std::to_string(HYPRIMATE_GLES2_MAX_VOLUME_ATLASES));
            if (request.packed_fields.size() > HYPRIMATE_GLES2_MAX_PACKED_FIELDS)
                return std::unexpected(
                    "packed field count " + std::to_string(request.packed_fields.size()) +
                    " exceeds ABI maximum " + std::to_string(HYPRIMATE_GLES2_MAX_PACKED_FIELDS));

            auto owned = std::make_unique<MarshalledSourceRequest>();
            auto &marshalled = *owned;
            // Only stage labels need NUL termination; the ABI borrows the
            // source views by length.
            marshalled.pass = std::string{request.pass};
            marshalled.vertex_label = std::string{request.vertex_label};
            marshalled.fragment_label = std::string{request.fragment_label};
            marshalled.volume_names.reserve(request.volume_atlases.size());
            marshalled.volume_bindings.reserve(request.volume_atlases.size());
            for (const auto &binding : request.volume_atlases) {
                marshalled.volume_names.emplace_back(binding.sampler_name);
                hyprimate_gles2_volume_binding record{};
                record.sampler_name = marshalled.volume_names.back().c_str();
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
                marshalled.volume_bindings.push_back(record);
            }
            marshalled.packed_names.reserve(request.packed_fields.size());
            marshalled.packed_bindings.reserve(request.packed_fields.size());
            for (const auto &binding : request.packed_fields) {
                marshalled.packed_names.emplace_back(binding.sampler_name);
                hyprimate_gles2_packed_field_binding record{};
                record.sampler_name = marshalled.packed_names.back().c_str();
                record.lanes = binding.lanes;
                marshalled.packed_bindings.push_back(record);
            }

            auto &abi_request = marshalled.abi_request;
            abi_request.struct_size = sizeof(abi_request);
            abi_request.abi_version = HYPRIMATE_GLES2_ABI_VERSION;
            abi_request.vertex_source =
                request.vertex_source.empty() ? "" : request.vertex_source.data();
            abi_request.vertex_length = static_cast<std::uint32_t>(request.vertex_source.size());
            abi_request.fragment_source =
                request.fragment_source.empty() ? "" : request.fragment_source.data();
            abi_request.fragment_length =
                static_cast<std::uint32_t>(request.fragment_source.size());
            abi_request.pass = marshalled.pass.c_str();
            abi_request.vertex_label = marshalled.vertex_label.c_str();
            abi_request.fragment_label = marshalled.fragment_label.c_str();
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
            abi_request.volume_atlases =
                marshalled.volume_bindings.empty() ? nullptr : marshalled.volume_bindings.data();
            abi_request.volume_atlas_count =
                static_cast<std::uint32_t>(marshalled.volume_bindings.size());
            abi_request.packed_fields =
                marshalled.packed_bindings.empty() ? nullptr : marshalled.packed_bindings.data();
            abi_request.packed_field_count =
                static_cast<std::uint32_t>(marshalled.packed_bindings.size());
            return owned;
        }
    }  // namespace

    // One successfully loaded sidecar. The destructor closes the handle;
    // outcomes handed to callers are deep copies, so nothing dangles.
    struct Gles2SidecarLoader::Abi {
        void *handle = nullptr;
        AbiVersionFn abi_version = nullptr;
        TranslateFn translate = nullptr;
        TranslateSourcesFn translate_sources = nullptr;
        TranslateMrtSourcesFn translate_mrt_sources = nullptr;
        ResultDestroyFn destroy = nullptr;
        MrtResultDestroyFn mrt_destroy = nullptr;
        ~Abi() {
            if (handle) dlclose(handle);
        }
    };

    Gles2SidecarLoader::Gles2SidecarLoader(std::string path, std::int32_t expected_abi)
        : m_path(path.empty() ? resolve_default_path() : std::move(path)),
          m_expected_abi(expected_abi) {
    }

    Gles2SidecarLoader::~Gles2SidecarLoader() {
        delete m_abi;
    }

    void Gles2SidecarLoader::translate_impl() {
        if (m_path.empty()) {
            cached_load_failure = load_failure(Gles2SidecarStatus::LibraryAbsent,
                "cannot resolve the sidecar path next to hyprimate.so");
            return;
        }
        void *handle = dlopen(m_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            const char *error = dlerror();
            cached_load_failure = load_failure(Gles2SidecarStatus::LibraryAbsent,
                std::string{"cannot open sidecar '"} + m_path +
                    "': " + (error ? error : "unknown error"));
            return;
        }
        auto *abi = new (std::nothrow) Abi;
        if (!abi) {
            dlclose(handle);
            cached_load_failure =
                load_failure(Gles2SidecarStatus::LibraryAbsent, "sidecar allocation failed");
            return;
        }
        abi->handle = handle;
        abi->abi_version =
            reinterpret_cast<AbiVersionFn>(dlsym(handle, "hyprimate_gles2_abi_version"));
        abi->translate = reinterpret_cast<TranslateFn>(dlsym(handle, "hyprimate_gles2_translate"));
        abi->translate_sources = reinterpret_cast<TranslateSourcesFn>(
            dlsym(handle, "hyprimate_gles2_translate_sources"));
        abi->translate_mrt_sources = reinterpret_cast<TranslateMrtSourcesFn>(
            dlsym(handle, "hyprimate_gles2_translate_mrt_sources"));
        abi->destroy =
            reinterpret_cast<ResultDestroyFn>(dlsym(handle, "hyprimate_gles2_result_destroy"));
        abi->mrt_destroy = reinterpret_cast<MrtResultDestroyFn>(
            dlsym(handle, "hyprimate_gles2_mrt_result_destroy"));
        if (!abi->abi_version || !abi->translate || !abi->translate_sources ||
            !abi->translate_mrt_sources || !abi->destroy || !abi->mrt_destroy) {
            const std::string missing =
                !abi->abi_version
                    ? "hyprimate_gles2_abi_version"
                    : (!abi->translate
                              ? "hyprimate_gles2_translate"
                              : (!abi->translate_sources
                                        ? "hyprimate_gles2_translate_sources"
                                        : (!abi->translate_mrt_sources
                                                  ? "hyprimate_gles2_translate_mrt_sources"
                                                  : (!abi->destroy
                                                            ? "hyprimate_gles2_result_destroy"
                                                            : "hyprimate_gles2_mrt_result_"
                                                              "destroy"))));
            delete abi;
            cached_load_failure = load_failure(Gles2SidecarStatus::SymbolMissing,
                "sidecar '" + m_path + "' does not export " + missing);
            return;
        }
        const std::int32_t reported = abi->abi_version();
        if (reported != m_expected_abi) {
            delete abi;
            cached_load_failure = load_failure(Gles2SidecarStatus::AbiMismatch,
                "sidecar '" + m_path + "' reports ABI version " + std::to_string(reported) +
                    ", host requires " + std::to_string(m_expected_abi));
            return;
        }
        m_abi = abi;
    }

    Gles2SidecarOutcome Gles2SidecarLoader::translate(const Gles2SidecarRequest &request) {
        std::call_once(m_load_once, [this] { translate_impl(); });
        if (!m_abi) return cached_load_failure;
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
            const std::int32_t status = m_abi->translate(&abi_request, &abi_result);
            if (status != HYPRIMATE_GLES2_OK) {
                m_abi->destroy(&abi_result);
                return load_failure(Gles2SidecarStatus::CallFailed,
                    "hyprimate_gles2_translate returned " + std::to_string(status));
            }

            Gles2SidecarOutcome outcome = outcome_from_result(abi_result);
            m_abi->destroy(&abi_result);
            return outcome;
        } catch (...) {
            return load_failure(
                Gles2SidecarStatus::CallFailed, "sidecar translation failed in the host loader");
        }
    }

    std::pair<Gles2SidecarOutcome, Gles2SidecarOutcome> Gles2SidecarLoader::translate_sources(
        const Gles2SidecarSourceRequest &request) {
        std::call_once(m_load_once, [this] { translate_impl(); });
        if (!m_abi) return {cached_load_failure, cached_load_failure};
        const auto marshalled = marshal_source_request(request);
        if (!marshalled) {
            const auto failure = load_failure(Gles2SidecarStatus::CallFailed, marshalled.error());
            return {failure, failure};
        }

        hyprimate_gles2_result vertex_result{};
        vertex_result.struct_size = sizeof(vertex_result);
        hyprimate_gles2_result fragment_result{};
        fragment_result.struct_size = sizeof(fragment_result);

        try {
            const std::int32_t status = m_abi->translate_sources(
                &(*marshalled)->abi_request, &vertex_result, &fragment_result);
            if (status != HYPRIMATE_GLES2_OK) {
                m_abi->destroy(&vertex_result);
                m_abi->destroy(&fragment_result);
                const auto failure = load_failure(Gles2SidecarStatus::CallFailed,
                    "hyprimate_gles2_translate_sources returned " + std::to_string(status));
                return {failure, failure};
            }
            auto vertex = outcome_from_result(vertex_result);
            auto fragment = outcome_from_result(fragment_result);
            m_abi->destroy(&vertex_result);
            m_abi->destroy(&fragment_result);
            return {std::move(vertex), std::move(fragment)};
        } catch (...) {
            // Parsing or the call threw: release whatever the sidecar allocated
            // so neither result leaks, and report a uniform failure for the pair.
            m_abi->destroy(&vertex_result);
            m_abi->destroy(&fragment_result);
            const auto failure = load_failure(
                Gles2SidecarStatus::CallFailed, "sidecar translation failed in the host loader");
            return {failure, failure};
        }
    }

    Gles2SidecarMrtOutcome Gles2SidecarLoader::translate_mrt_sources(
        const Gles2SidecarSourceRequest &request) {
        std::call_once(m_load_once, [this] { translate_impl(); });
        Gles2SidecarMrtOutcome outcome;
        if (!m_abi) {
            outcome.vertex = cached_load_failure;
            return outcome;
        }
        const auto marshalled = marshal_source_request(request);
        if (!marshalled) {
            outcome.vertex = load_failure(Gles2SidecarStatus::CallFailed, marshalled.error());
            return outcome;
        }

        hyprimate_gles2_mrt_result abi_result{};
        abi_result.struct_size = sizeof(abi_result);
        try {
            const std::int32_t status =
                m_abi->translate_mrt_sources(&(*marshalled)->abi_request, &abi_result);
            if (status != HYPRIMATE_GLES2_OK) {
                m_abi->mrt_destroy(&abi_result);
                outcome.vertex = load_failure(Gles2SidecarStatus::CallFailed,
                    "hyprimate_gles2_translate_mrt_sources returned " + std::to_string(status));
                return outcome;
            }
            outcome.vertex = outcome_from_result(abi_result.vertex);
            outcome.variants.reserve(abi_result.variant_count);
            for (std::uint32_t index = 0; index < abi_result.variant_count; ++index) {
                const auto &record = abi_result.variants[index];
                outcome.variants.push_back(Gles2SidecarMrtVariant{
                    .location = record.location,
                    .fragment = outcome_from_result(record.fragment),
                });
            }
            m_abi->mrt_destroy(&abi_result);
            return outcome;
        } catch (...) {
            // The call or the deep copy threw: release whatever the sidecar
            // allocated and report a uniform failure with no variants.
            m_abi->mrt_destroy(&abi_result);
            Gles2SidecarMrtOutcome failed;
            failed.vertex = load_failure(
                Gles2SidecarStatus::CallFailed, "sidecar translation failed in the host loader");
            return failed;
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

    Gles2SidecarMrtOutcome translate_gles2_mrt_sources_via_sidecar(
        const Gles2SidecarSourceRequest &request) {
        return default_gles2_sidecar_loader().translate_mrt_sources(request);
    }
}  // namespace hyprimate::shader
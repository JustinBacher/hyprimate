#pragma once

#include <functional>
#include <memory>
#include <span>
#include <utility>

#include "Types.hpp"

namespace hyprimate::compute {
    struct GlResolver {
        using Proc = void (*)();
        Proc (*resolve)(const char *, void *) noexcept = nullptr;
        bool (*is_current)(void *) noexcept = nullptr;
        void *owner = nullptr;
    };
    struct StageLimits {
        unsigned inputs{}, outputs{}, parameter_components{}, combined_output_resources{};
        bool available{};
        std::string reason;
    };
    struct Capabilities {
        unsigned major{}, minor{}, texture_size{}, viewport_width{}, viewport_height{};
        unsigned width{}, height{}, combined_samplers{}, image_units{};
        std::array<unsigned, 3> group_count{}, local_size{};
        unsigned invocations{};
        StageLimits native, slibs;
        // R32I, RGBA32I, R32UI, RGBA32UI.
        std::array<bool, 4> formats{};
        std::uint64_t max_pixels = MAX_PIXELS;
        std::size_t max_field_bytes = MAX_FIELD_BYTES;
        std::string vendor, renderer, version;
    };
    struct Statistics {
        std::uint64_t compiles{}, allocations{}, pool_hits{}, native_dispatches{},
            slibs_dispatches{}, samples{};
        std::uint64_t barriers{}, fetch_barriers{}, framebuffer_barriers{}, update_barriers{},
            image_barriers{};
        std::uint64_t upload_bytes{}, copy_bytes{}, readback_bytes{}, uniform_updates{};
        std::size_t live_bytes{}, idle_bytes{};
    };
    namespace detail {
        struct State;
        struct Program;
        struct Storage;
        struct Scope;
    }  // namespace detail
    class Device;
    class Batch;

    struct SampledField {
        // width/height are the logical extent; physical_width is the packed physical
        // row stride (width * lanes); lanes is the per-element lane count.
        unsigned texture{}, width{}, height{}, physical_width{}, lanes{};
        FieldDesc desc;

        // True while the sampled Field lease and its owning Device still hold texture.
        [[nodiscard]] bool alive() const noexcept;

      private:
        friend Device;
        std::weak_ptr<const detail::State> m_state;
        std::weak_ptr<const void> m_lease;
    };

    class Kernel {
      public:
        Kernel() noexcept = default;
        Kernel(Kernel &&) noexcept = default;
        Kernel &operator=(Kernel &&) noexcept = default;
        [[nodiscard]] Backend backend() const noexcept;
        [[nodiscard]] std::string_view fallback_reason() const noexcept;

      private:
        friend Device;
        friend Batch;
        std::weak_ptr<detail::State> m_state;
        std::shared_ptr<const detail::Program> m_program;
    };
    class Field {
      public:
        Field() noexcept;
        ~Field();
        Field(Field &&) noexcept;
        Field &operator=(Field &&) noexcept;
        [[nodiscard]] FieldDesc descriptor() const noexcept {
            return m_desc;
        }
        [[nodiscard]] Layout layout() const noexcept {
            return m_layout;
        }
        // Relinquish ownership without GL; a still-live owner retires it on next entry.
        void abandon() noexcept;

      private:
        friend Device;
        friend Batch;
        void reset() noexcept;
        std::weak_ptr<detail::State> m_state;
        std::unique_ptr<detail::Storage> m_storage;
        std::shared_ptr<const void> m_lease;
        FieldDesc m_desc;
        Layout m_layout{};
    };
    class FieldPair {
      public:
        FieldPair(Field first, Field second) noexcept
            : m_read(std::move(first)), m_write(std::move(second)) {
        }
        [[nodiscard]] const Field &read() const noexcept {
            return m_read;
        }
        [[nodiscard]] Field &write() noexcept {
            return m_write;
        }
        void swap() noexcept {
            std::swap(m_read, m_write);
        }

      private:
        Field m_read, m_write;
    };
    using KernelSet = std::span<const std::reference_wrapper<const Kernel>>;
    using FieldsIn = std::span<const Field *const>;
    using FieldsOut = std::span<Field *const>;

    class Batch {
      public:
        Batch() noexcept;
        ~Batch();
        Batch(Batch &&) noexcept;
        Batch &operator=(Batch &&) noexcept;
        [[nodiscard]] Result<void> dispatch(
            const Kernel &, FieldsIn, FieldsOut, std::span<const ParameterValue>);

      private:
        friend Device;
        void reset() noexcept;
        std::weak_ptr<detail::State> m_state;
    };
    class Device {
      public:
        Device() noexcept = default;
        ~Device();
        Device(Device &&) noexcept;
        Device &operator=(Device &&) noexcept;
        [[nodiscard]] Result<void> initialize(
            GlResolver resolver, Backend preference = Backend::Auto);
        [[nodiscard]] const Capabilities &capabilities() const noexcept;
        [[nodiscard]] Statistics statistics() const noexcept;
        [[nodiscard]] Result<Kernel> prepare(const KernelDesc &);
        [[nodiscard]] Result<Field> allocate(FieldDesc);
        // A live Batch exclusively borrows GL state (program, texture/sampler/image
        // bindings, framebuffers, VAO and raster state); callers must not issue GL
        // calls or mutate GL state until the Batch is destroyed or reset. Pre-begin
        // GL errors are drained once as the batch baseline, and per-dispatch driver
        // errors still fail closed.
        [[nodiscard]] Result<Batch> begin(KernelSet);
        [[nodiscard]] Result<void> upload(Field &, std::span<const std::byte>);
        // Explicit blocking diagnostic/offline transfer.
        [[nodiscard]] Result<void> readback(const Field &, std::span<std::byte>);
        [[nodiscard]] Result<void> copy(const Field &, Field &);
        // Immediate same-context draw only. Do not retain the name across writes, swaps or release.
        [[nodiscard]] Result<SampledField> sample(const Field &);
        // Same owner/context as sample(); includes pooled and deferred field
        // textures. Membership does not bind, synchronize, or retire storage.
        [[nodiscard]] bool owns_texture(unsigned name) const noexcept;
        [[nodiscard]] Result<void> release();
        void abandon() noexcept;

      private:
        std::shared_ptr<detail::State> m_state;
    };
}  // namespace hyprimate::compute

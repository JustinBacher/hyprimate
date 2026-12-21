#pragma once

#include <atomic>
#include <list>
#include <thread>
#include <unordered_set>

#include "Backend.hpp"
#include "Gles2Compute.hpp"
#include "gl/Gles2PixelTransfer.hpp"

namespace hyprimate::compute::detail {
    struct Storage {
        GLuint name{};
        GLenum format{};
        unsigned width{}, height{};
        std::size_t bytes{};
        std::uint64_t access{}, image_write{};
        bool faulted{};
        Storage *deferred_next{};
    };
    struct Program {
        struct Input {
            GLint sampler, size;
        };
        // Uniform locations of one linked GL program.
        struct Linked {
            GLuint name{};
            GLint domain = -1, width = -1;
            std::vector<Input> inputs;
            std::vector<GLint> parameters;
        };
        KernelDesc desc;
        Backend backend = Backend::Auto;
        // Native single-dispatch program for desc.loop, when the device allows one.
        std::optional<Linked> loop;
        std::string loop_reason;
        std::shared_ptr<Gles2ComputeExecutor> gles2_executor;
        std::string fallback;
        bool gles2 = false;
        GLuint name{};
        GLint domain = -1, width = -1;
        std::vector<Input> inputs;
        std::vector<GLint> parameters;
    };
    struct Unit {
        GLint texture{}, sampler{};
        bool used{};
    };
    struct Scope {
        std::vector<Unit> units;
        std::vector<ImageBinding> images;
        std::vector<OutputBinding> outputs;
        unsigned samplers{}, native_outputs{}, raster_outputs{};
        GLuint program{};
        GLenum active_texture{};
        std::vector<Gles2ComputeGpuBinding> gles2_inputs;
        std::vector<GLuint> gles2_outputs;
        bool active{}, faulted{}, uses_samplers{};
    };
    struct State {
        using ColorMask = void(GL_APIENTRYP)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
        using TestIndexed = GLboolean(GL_APIENTRYP)(GLenum, GLuint);
        using SetIndexed = void(GL_APIENTRYP)(GLenum, GLuint);
        GlResolver resolver;
        Backend preference = Backend::Auto;
        std::thread::id thread;
        Capabilities caps;
        Statistics stats;
        NativeBackend native;
        RasterPointer raster;
        Scope scope;
        GLuint draw_fb{}, read_fb{};
        ColorMask indexed_mask{};
        TestIndexed scissor_enabled{};
        SetIndexed enable_scissor{}, disable_scissor{};
        bool primitives_query{}, window_rectangles{}, reverse_pack_rows{}, alive = true;
        bool gles2{};
        gl::Gles2PixelTransferCaps gles2_pixel_transfer{};
        std::atomic_bool stranded_batch{};
        std::atomic<Storage *> deferred{};
        std::atomic<std::size_t> held_bytes{};
        std::list<std::unique_ptr<Storage>> idle;
        std::unordered_set<GLuint> names;
        std::vector<std::shared_ptr<const Program>> kernels;
        std::vector<std::vector<GLenum>> raster_formats;
        std::unique_ptr<std::uint32_t[]> staging;
        std::uint64_t serial{}, fetch{}, framebuffer{}, update{}, image{};

        ~State();
        [[nodiscard]] bool current() const noexcept {
            return thread == std::this_thread::get_id() && alive &&
                   resolver.is_current(resolver.owner);
        }
        [[nodiscard]] Result<void> enter(bool inside_batch = false) const;
        [[nodiscard]] Result<void> can_change_program() const;
        [[nodiscard]] bool rectangles_active() const;
        void end_batch() noexcept;
        void release_gl() noexcept;
        void recycle(std::unique_ptr<Storage>) noexcept;
        void account_held(const Storage &) noexcept;
        void release_held(const Storage &) noexcept;
        void defer_retirement(std::unique_ptr<Storage>) noexcept;
        void drain_retirements() noexcept;
        [[nodiscard]] GLbitfield image_hazard(const Storage &) const;
        [[nodiscard]] GLbitfield write_hazard(const Storage &, GLbitfield consumer) const;
        void synchronize(GLbitfield bits);
        [[nodiscard]] Result<void> initialize_storage(std::span<const std::string_view> extensions);
        [[nodiscard]] Result<std::unique_ptr<Storage>> acquire(Type, Layout);
        [[nodiscard]] Result<void> preflight_outputs(std::span<const Slot>);
        [[nodiscard]] Result<void> scrub(Storage &);
        [[nodiscard]] Result<void> upload(Storage &, FieldDesc, Layout, std::span<const std::byte>);
        [[nodiscard]] Result<void> readback(Storage &, FieldDesc, Layout, std::span<std::byte>);
        [[nodiscard]] Result<void> copy(Storage &, Storage &);
    };
    [[nodiscard]] Result<GLuint> prepare_raster(const KernelDesc &, GLuint fragment_shader);
}  // namespace hyprimate::compute::detail

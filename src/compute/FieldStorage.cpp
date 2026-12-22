#include <algorithm>
#include <cstring>
#include <new>
#include <optional>

#include "DevicePrivate.hpp"
#include "Gles2Compute.hpp"
#include "gl/GlScopes.hpp"
#include "gl/Gles2PixelTransfer.hpp"
#include "gl/PixelPack.hpp"
#include "gl/Storage.hpp"
#include "shared/ScopeExit.hpp"

namespace hyprimate::compute {
    using namespace detail;
    namespace {
        constexpr std::size_t MAX_IDLE_BYTES = 16 * 1024 * 1024;
        constexpr unsigned STAGING_WORDS = 256 * 1024;
        constexpr std::array FORMATS{GL_R32I, GL_RGBA32I, GL_R32UI, GL_RGBA32UI};
        constexpr GLenum COLOR_ATTACHMENT = GL_COLOR_ATTACHMENT0;

        bool signed_format(GLenum format) {
            return format == GL_R32I || format == GL_RGBA32I;
        }
        GLenum transfer_type(GLenum format) {
            return signed_format(format) ? GL_INT : GL_UNSIGNED_INT;
        }

        struct Attachment {
            GLenum target;
            GLuint previous;
            Attachment(GLenum target, GLuint fbo, GLuint texture)
                : target(target),
                  previous(static_cast<GLuint>(
                      integer(target == GL_FRAMEBUFFER        ? GL_FRAMEBUFFER_BINDING
                              : target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING
                                                              : GL_DRAW_FRAMEBUFFER_BINDING))) {
                glBindFramebuffer(target, fbo);
                glFramebufferTexture2D(target, COLOR_ATTACHMENT, GL_TEXTURE_2D, texture, 0);
                if (target == GL_READ_FRAMEBUFFER)
                    glReadBuffer(COLOR_ATTACHMENT);
                else if (target == GL_DRAW_FRAMEBUFFER)
                    glDrawBuffers(1, &COLOR_ATTACHMENT);
            }
            ~Attachment() {
                glFramebufferTexture2D(target, COLOR_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
                glBindFramebuffer(target, previous);
            }
            [[nodiscard]] bool complete() const {
                return glCheckFramebufferStatus(target) == GL_FRAMEBUFFER_COMPLETE;
            }
        };
        Result<void> packed_gl_status(std::string_view operation) {
            if (const GLenum error = glGetError(); error != GL_NO_ERROR)
                return std::unexpected(
                    std::string(operation) + ": GLES 2.0 error " + std::to_string(error));
            return {};
        }
        Result<GLuint> texture_2d(GLenum format,
            unsigned width,
            unsigned height,
            const gl::Gles2PixelTransferCaps *packed = nullptr) {
            const gl::ScopedTextureBinding save;
            GLuint name{};
            glGenTextures(1, &name);
            if (!name) return std::unexpected("cannot generate a compute field texture");
            glBindTexture(GL_TEXTURE_2D, name);
            if (packed) {
                const gl::Gles2ClientPixelTransfer unpack(
                    *packed, gl::Gles2ClientPixelTransfer::Direction::Unpack);
                glTexImage2D(GL_TEXTURE_2D,
                    0,
                    GL_RGBA,
                    width,
                    height,
                    0,
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    nullptr);
                if (auto status = packed_gl_status("allocating byte-exact compute storage");
                    !status) {
                    glDeleteTextures(1, &name);
                    return std::unexpected(std::move(status.error()));
                }
            } else if (!gl::allocate_texture_2d(
                           format, static_cast<GLsizei>(width), static_cast<GLsizei>(height))) {
                glDeleteTextures(1, &name);
                return std::unexpected("cannot allocate immutable compute texture storage");
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return name;
        }
        // Issue rectangular strips over the x-fastest logical prefix; padding never becomes a CPU
        // element.
        template <class Transfer>
        void strips(Layout layout, unsigned rows_per_strip, Transfer transfer) {
            const auto wholeRows = layout.elements / layout.width;
            for (unsigned row = 0; row < wholeRows;) {
                const auto rows = std::min(wholeRows - row, rows_per_strip);
                transfer(row, layout.width, rows);
                row += rows;
            }
            if (const auto tail = layout.elements % layout.width) transfer(wholeRows, tail, 1);
        }
    }  // namespace

    State::~State() {
        for (const auto *storage = deferred.load(std::memory_order_relaxed); storage;) {
            const auto next = storage->deferred_next;
            delete storage;
            storage = next;
        }
    }
    void State::defer_retirement(std::unique_ptr<Storage> owned) noexcept {
        auto *storage = owned.release();
        auto *head = deferred.load(std::memory_order_relaxed);
        do {
            storage->deferred_next = head;
        } while (!deferred.compare_exchange_weak(
            head, storage, std::memory_order_release, std::memory_order_relaxed));
    }
    void State::drain_retirements() noexcept {
        for (auto *storage = deferred.exchange(nullptr, std::memory_order_acquire); storage;) {
            auto *next = storage->deferred_next;
            storage->deferred_next = nullptr;
            recycle(std::unique_ptr<Storage>(storage));
            storage = next;
        }
    }

    Result<void> State::initialize_storage(std::span<const std::string_view> extensions) {
        const bool core = caps.major > 3 || (caps.major == 3 && caps.minor >= 2);
        const bool ext = std::ranges::find(extensions,
                             std::string_view("GL_EXT_draw_buffers_indexed")) != extensions.end();
        const bool oes = std::ranges::find(extensions,
                             std::string_view("GL_OES_draw_buffers_indexed")) != extensions.end();
        if (core || ext || oes) {
            if (resolver.resolve) {
                if (core)
                    indexed_mask = reinterpret_cast<ColorMask>(
                        resolver.resolve("glColorMaski", resolver.owner));
                if (!indexed_mask && ext)
                    indexed_mask = reinterpret_cast<ColorMask>(
                        resolver.resolve("glColorMaskiEXT", resolver.owner));
                if (!indexed_mask && oes)
                    indexed_mask = reinterpret_cast<ColorMask>(
                        resolver.resolve("glColorMaskiOES", resolver.owner));
            }
            if (!indexed_mask)
                return std::unexpected(
                    "driver advertises indexed color masks but the resolver cannot preserve them");
        }
        const bool viewportOes = std::ranges::find(extensions,
                                     std::string_view("GL_OES_viewport_array")) != extensions.end();
        const bool viewportNv = std::ranges::find(extensions,
                                    std::string_view("GL_NV_viewport_array")) != extensions.end();
        if (viewportOes || viewportNv) {
            const auto load = [&](const char *test, const char *enable, const char *disable) {
                if (!resolver.resolve) return false;
                scissor_enabled =
                    reinterpret_cast<TestIndexed>(resolver.resolve(test, resolver.owner));
                enable_scissor =
                    reinterpret_cast<SetIndexed>(resolver.resolve(enable, resolver.owner));
                disable_scissor =
                    reinterpret_cast<SetIndexed>(resolver.resolve(disable, resolver.owner));
                return scissor_enabled && enable_scissor && disable_scissor;
            };
            const bool loaded =
                (viewportOes && load("glIsEnablediOES", "glEnableiOES", "glDisableiOES")) ||
                (viewportNv && load("glIsEnablediNV", "glEnableiNV", "glDisableiNV"));
            if (!loaded)
                return std::unexpected(
                    "driver advertises indexed viewports but the resolver cannot preserve scissor "
                    "indices");
        }
        glGenFramebuffers(1, &draw_fb);
        if (gles2) {
            gles2_pixel_transfer = gl::Gles2PixelTransferCaps{extensions};
            if (!draw_fb || !caps.width || !caps.height)
                return std::unexpected("cannot create the GLES 2.0 compute transfer framebuffer");
            const auto probe = texture_2d(GL_RGBA, 1, 1, &gles2_pixel_transfer);
            if (!probe) return std::unexpected(probe.error());
            const hyprimate::ScopeExit release{[&]() noexcept { glDeleteTextures(1, &*probe); }};
            const Attachment test(GL_FRAMEBUFFER, draw_fb, *probe);
            if (!test.complete())
                return std::unexpected("GLES 2.0 compute requires a renderable RGBA8 texture");
            if (auto status = packed_gl_status("probing GLES 2.0 compute storage"); !status)
                return status;
            caps.formats[2] = caps.formats[3] = true;
            return {};
        }
        glGenFramebuffers(1, &read_fb);
        if (!draw_fb || !read_fb || !caps.width || !caps.height)
            return std::unexpected("cannot create private compute transfer framebuffers");
        for (std::size_t i = 0; i < FORMATS.size(); ++i) {
            const auto tex = texture_2d(FORMATS[i], 1, 1);
            if (!tex) continue;
            {
                const Attachment read(GL_READ_FRAMEBUFFER, read_fb, *tex);
                const Attachment draw(GL_DRAW_FRAMEBUFFER, draw_fb, *tex);
                caps.formats[i] = read.complete() && draw.complete();
            }
            glDeleteTextures(1, &*tex);
        }
        if (std::ranges::none_of(caps.formats, [](bool supported) { return supported; }))
            return std::unexpected(
                "no portable integer field storage format is framebuffer complete");
        return {};
    }
    Result<void> State::preflight_outputs(std::span<const Slot> outputs) {
        if (outputs.size() == 1)
            return {};  // Every individual format was checked at initialization.
        const auto slotFormat = [](const Slot &slot) { return detail::format(slot.type); };
        for (const auto &known : raster_formats)
            if (std::ranges::equal(known, outputs, {}, std::identity{}, slotFormat)) return {};

        GLuint previous = static_cast<GLuint>(integer(GL_DRAW_FRAMEBUFFER_BINDING));
        std::vector<GLuint> names(outputs.size());
        const hyprimate::ScopeExit cleanup{[&] noexcept {
            for (std::size_t i = 0; i < names.size(); ++i)
                if (names[i])
                    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,
                        COLOR_ATTACHMENT + static_cast<GLenum>(i),
                        GL_TEXTURE_2D,
                        0,
                        0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previous);
            glDeleteTextures(static_cast<GLsizei>(names.size()), names.data());
        }};
        std::vector<GLenum> attachments(outputs.size());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fb);
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            auto texture = texture_2d(slotFormat(outputs[i]), 1, 1);
            if (!texture) return std::unexpected("SLIBS MRT probe: " + texture.error());
            names[i] = *texture;
            attachments[i] = COLOR_ATTACHMENT + static_cast<GLenum>(i);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachments[i], GL_TEXTURE_2D, *texture, 0);
        }
        glDrawBuffers(static_cast<GLsizei>(attachments.size()), attachments.data());
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            return std::unexpected(
                "SLIBS MRT probe: output format tuple is not framebuffer complete");
        std::ranges::transform(outputs, attachments.begin(), slotFormat);
        raster_formats.push_back(std::move(attachments));
        return {};
    }

    Result<std::unique_ptr<Storage>> State::acquire(Type type, Layout layout) {
        const auto nativeFormat = detail::format(type);
        const auto index = std::ranges::find(FORMATS, nativeFormat) - FORMATS.begin();
        const GLenum sizedFormat = gles2 ? GL_RGBA : nativeFormat;
        const unsigned width = gles2 ? layout.width * type.lanes : layout.width;
        if (!caps.formats[index])
            return std::unexpected(
                "requested compute storage format is not framebuffer renderable");
        if (rectangles_active())
            return std::unexpected(
                "cannot clear a compute field with active EXT_window_rectangles");
        drain_retirements();
        std::unique_ptr<Storage> storage;
        const auto match = std::ranges::find_if(idle, [&](const auto &candidate) {
            return candidate->format == sizedFormat && candidate->width == width &&
                   candidate->height == layout.height;
        });
        if (match != idle.end()) {
            storage = std::move(*match);
            idle.erase(match);
            stats.idle_bytes -= storage->bytes;
            ++stats.pool_hits;
        } else {
            storage = std::make_unique<Storage>();
            const auto tex = texture_2d(
                sizedFormat, width, layout.height, gles2 ? &gles2_pixel_transfer : nullptr);
            if (!tex) return std::unexpected(tex.error());
            storage->name = *tex;
            storage->format = sizedFormat;
            storage->width = width;
            storage->height = layout.height;
            storage->bytes = layout.storage_bytes;
            names.insert(*tex);
            ++stats.allocations;
        }
        if (auto cleared = scrub(*storage); !cleared) {
            const auto name = storage->name;
            glDeleteTextures(1, &name);
            names.erase(name);
            return std::unexpected(std::move(cleared.error()));
        }
        stats.live_bytes += storage->bytes;
        account_held(*storage);
        return storage;
    }
    void State::recycle(std::unique_ptr<Storage> storage) noexcept {
        stats.live_bytes -= storage->bytes;
        const auto drop = [&](GLuint name) {
            glDeleteTextures(1, &name);
            names.erase(name);
        };
        if (storage->faulted || storage->bytes > MAX_IDLE_BYTES) {
            drop(storage->name);
            return;
        }
        while (stats.idle_bytes > MAX_IDLE_BYTES - storage->bytes) {
            const auto &oldest = idle.back();
            stats.idle_bytes -= oldest->bytes;
            drop(oldest->name);
            idle.pop_back();
        }
        const auto name = storage->name;
        const auto bytes = storage->bytes;
        try {
            idle.push_front(std::move(storage));
            stats.idle_bytes += bytes;
        } catch (const std::bad_alloc &) {
            drop(name);
        }
    }
    Result<void> State::scrub(Storage &storage) {
        const Attachment target(
            gles2 ? GL_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER, draw_fb, storage.name);
        if (!target.complete()) return std::unexpected("compute clear framebuffer is not complete");
        const gl::ScissorDisabledScope scissor{scissor_enabled, enable_scissor, disable_scissor, 0};
        const gl::ColorMaskScope mask{std::array<GLboolean, 4>{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE},
            gl::ColorMaskScope::SExactRoute{indexed_mask}};
        if (gles2) {
            std::array<GLfloat, 4> clear{};
            glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glClearColor(clear[0], clear[1], clear[2], clear[3]);
            if (auto status = packed_gl_status("scrubbing packed compute storage"); !status)
                return status;
        } else {
            const gl::RasterizerDiscardDisabledScope discard;
            synchronize(write_hazard(storage, FRAMEBUFFER_BARRIER));
            if (signed_format(storage.format)) {
                constexpr std::array<GLint, 4> zero{};
                glClearBufferiv(GL_COLOR, 0, zero.data());
            } else {
                constexpr std::array<GLuint, 4> zero{};
                glClearBufferuiv(GL_COLOR, 0, zero.data());
            }
        }
        storage.access = ++serial;
        storage.image_write = 0;
        return {};
    }
    Result<void> State::upload(
        Storage &storage, FieldDesc desc, Layout layout, std::span<const std::byte> data) {
        if (data.size() != layout.logical_bytes)
            return std::unexpected("upload size does not match field's logical bytes");
        if (gles2) {
            const gl::ScopedTextureBinding saved;
            const gl::Gles2ClientPixelTransfer unpack(
                gles2_pixel_transfer, gl::Gles2ClientPixelTransfer::Direction::Unpack);
            glBindTexture(GL_TEXTURE_2D, storage.name);
            const auto lanes = desc.type.lanes;
            if (lanes == 1) {
                // Logical bytes already equal the planar texel order.
                strips(layout, layout.height, [&](unsigned y, unsigned w, unsigned h) {
                    glTexSubImage2D(GL_TEXTURE_2D,
                        0,
                        0,
                        y,
                        w,
                        h,
                        GL_RGBA,
                        GL_UNSIGNED_BYTE,
                        data.data() + std::size_t{y} * layout.width * 4);
                });
            } else {
                // The texel grid is planar per lane; bridge the Device-convention
                // interleaved logical bytes through the shared pack codec.
                auto packed = gles2_pack_input(desc, layout, data);
                if (!packed) return std::unexpected(std::move(packed.error()));
                glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    0,
                    0,
                    static_cast<GLsizei>(layout.width * lanes),
                    static_cast<GLsizei>(layout.height),
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    packed->data());
            }
            if (auto status = packed_gl_status("uploading packed compute storage"); !status)
                return status;
            storage.access = ++serial;
            stats.upload_bytes += layout.logical_bytes;
            return {};
        }
        const bool pad = desc.type.lanes == 2 || desc.type.lanes == 3;
        if (pad && !staging)
            staging = std::make_unique_for_overwrite<std::uint32_t[]>(STAGING_WORDS);
        const gl::ScopedTextureBinding saved;
        const gl::ClientPixelUnpack unpack;
        glBindTexture(GL_TEXTURE_2D, storage.name);
        synchronize(write_hazard(storage, UPDATE_BARRIER));
        const auto channels = desc.type.lanes;
        const auto pixelFormat = channels == 1 ? GL_RED_INTEGER : GL_RGBA_INTEGER;
        strips(layout,
            pad ? STAGING_WORDS / (4 * layout.width) : layout.height,
            [&](unsigned y, unsigned w, unsigned h) {
                const auto *logical = data.data() + std::size_t{y} * layout.width * channels * 4;
                const void *source = logical;
                if (pad) {
                    for (unsigned i = 0; i < w * h; ++i) {
                        auto *physical = staging.get() + 4 * i;
                        std::memcpy(physical, logical + i * channels * 4, channels * 4);
                        std::fill(physical + channels, physical + 4, 0);
                    }
                    source = staging.get();
                }
                glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    0,
                    static_cast<GLint>(y),
                    static_cast<GLsizei>(w),
                    static_cast<GLsizei>(h),
                    pixelFormat,
                    transfer_type(storage.format),
                    source);
            });
        storage.access = ++serial;
        storage.image_write = 0;
        stats.upload_bytes += layout.logical_bytes;
        return {};
    }
    Result<void> State::readback(
        Storage &storage, FieldDesc desc, Layout layout, std::span<std::byte> data) {
        if (data.size() != layout.logical_bytes)
            return std::unexpected("readback size does not match field's logical bytes");
        if (gles2) {
            const Attachment source(GL_FRAMEBUFFER, draw_fb, storage.name);
            if (!source.complete())
                return std::unexpected("packed compute read framebuffer is not complete");
            const gl::Gles2ClientPixelTransfer pack(
                gles2_pixel_transfer, gl::Gles2ClientPixelTransfer::Direction::Pack);
            const auto lanes = desc.type.lanes;
            if (lanes == 1) {
                // Physical texel order already equals the logical bytes.
                strips(layout, layout.height, [&](unsigned y, unsigned w, unsigned h) {
                    glReadPixels(0,
                        y,
                        w,
                        h,
                        GL_RGBA,
                        GL_UNSIGNED_BYTE,
                        data.data() + std::size_t{y} * layout.width * 4);
                });
            } else {
                // Read the planar texel grid, then bridge back to the Device-
                // convention interleaved logical bytes with the shared unpack codec.
                std::vector<std::byte> texels(
                    std::size_t{layout.width} * lanes * 4 * layout.height);
                glReadPixels(0,
                    0,
                    static_cast<GLsizei>(layout.width * lanes),
                    static_cast<GLsizei>(layout.height),
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    texels.data());
                auto logical = gles2_unpack_output(desc, layout, texels);
                if (!logical) return std::unexpected(std::move(logical.error()));
                std::memcpy(data.data(), logical->data(), logical->size());
            }
            if (auto status = packed_gl_status("reading packed compute storage"); !status)
                return status;
            storage.access = ++serial;
            stats.readback_bytes += layout.logical_bytes;
            return {};
        }
        const Attachment source(GL_READ_FRAMEBUFFER, read_fb, storage.name);
        if (!source.complete()) return std::unexpected("compute read framebuffer is not complete");
        const gl::ClientPixelPack pack(reverse_pack_rows);
        const auto channels = desc.type.lanes;
        if (channels != 4 && !staging)
            staging = std::make_unique_for_overwrite<std::uint32_t[]>(STAGING_WORDS);
        synchronize(write_hazard(storage, FRAMEBUFFER_BARRIER));
        strips(layout,
            channels == 4 ? layout.height : STAGING_WORDS / (4 * layout.width),
            [&](unsigned y, unsigned w, unsigned h) {
                auto *logical = data.data() + std::size_t{y} * layout.width * channels * 4;
                void *target = channels == 4 ? static_cast<void *>(logical) : staging.get();
                glReadPixels(0,
                    static_cast<GLint>(y),
                    static_cast<GLsizei>(w),
                    static_cast<GLsizei>(h),
                    GL_RGBA_INTEGER,
                    transfer_type(storage.format),
                    target);
                if (channels != 4) {
                    for (unsigned i = 0; i < w * h; ++i)
                        std::memcpy(
                            logical + i * channels * 4, staging.get() + i * 4, channels * 4);
                }
            });
        storage.access = ++serial;
        stats.readback_bytes += layout.logical_bytes;
        return {};
    }
    Result<void> State::copy(Storage &source, Storage &target) {
        if (rectangles_active())
            return std::unexpected("cannot blit a compute field with active EXT_window_rectangles");
        if (gles2) {
            const Attachment read(GL_FRAMEBUFFER, draw_fb, source.name);
            if (!read.complete())
                return std::unexpected("packed compute copy framebuffer is not complete");
            const gl::Texture2DBindingScope texture(target.name);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, source.width, source.height);
            if (auto status = packed_gl_status("copying packed compute storage"); !status)
                return status;
            source.access = target.access = ++serial;
            stats.copy_bytes += source.bytes;
            return {};
        }
        const Attachment read(GL_READ_FRAMEBUFFER, read_fb, source.name);
        const Attachment draw(GL_DRAW_FRAMEBUFFER, draw_fb, target.name);
        if (!read.complete() || !draw.complete())
            return std::unexpected("compute blit framebuffer is not complete");
        const gl::ScissorDisabledScope scissor{scissor_enabled, enable_scissor, disable_scissor, 0};
        synchronize(
            write_hazard(source, FRAMEBUFFER_BARRIER) | write_hazard(target, FRAMEBUFFER_BARRIER));
        const GLint w = static_cast<GLint>(source.width), h = static_cast<GLint>(source.height);
        glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        source.access = target.access = ++serial;
        target.image_write = 0;
        stats.copy_bytes += source.bytes;
        return {};
    }

    bool SampledField::alive() const noexcept {
        if (!texture || m_lease.expired()) return false;
        const auto state = m_state.lock();
        return state && state->alive && state->names.contains(texture);
    }

    Field::Field() noexcept = default;
    Field::~Field() {
        reset();
    }
    Field::Field(Field &&) noexcept = default;
    Field &Field::operator=(Field &&other) noexcept {
        if (this != &other) {
            reset();
            m_state = std::move(other.m_state);
            m_storage = std::move(other.m_storage);
            m_lease = std::move(other.m_lease);
            m_desc = other.m_desc;
            m_layout = other.m_layout;
        }
        return *this;
    }
    void Field::reset() noexcept {
        m_lease.reset();
        if (!m_storage) return;
        if (const auto state = m_state.lock()) {
            state->release_held(*m_storage);
            if (state->current() && !state->scope.active)
                state->recycle(std::move(m_storage));
            else
                state->defer_retirement(std::move(m_storage));
        }
        m_storage.reset();
        m_state.reset();
    }
    void Field::abandon() noexcept {
        m_lease.reset();
        if (!m_storage) return;
        if (const auto state = m_state.lock()) {
            state->release_held(*m_storage);
            state->defer_retirement(std::move(m_storage));
        }
        m_storage.reset();
        m_state.reset();
    }

    Result<Field> Device::allocate(FieldDesc desc) {
        if (!m_state) return std::unexpected("compute device is not initialized");
        auto &state = *m_state;
        if (auto entered = state.enter(); !entered)
            return std::unexpected(std::move(entered.error()));
        auto layout = [&]() -> Result<Layout> {
            if (!state.gles2)
                return field_layout(
                    desc, state.caps.width, state.caps.height, state.caps.max_field_bytes);
            if (desc.type.scalar != Element::Uint || type_name(desc.type).empty())
                return std::unexpected("GLES 2.0 compute storage requires unsigned 32-bit fields");
            const auto lanes = desc.type.lanes;
            auto packed = field_layout({{Element::Uint, 1}, desc.domain},
                state.caps.width / lanes,
                state.caps.height,
                state.caps.max_field_bytes / lanes);
            if (packed) {
                packed->logical_bytes *= lanes;
                packed->storage_bytes *= lanes;
            }
            return packed;
        }();
        if (!layout) return std::unexpected(layout.error());
        auto storage = state.acquire(desc.type, *layout);
        if (!storage) return std::unexpected(std::move(storage.error()));
        Field field;
        field.m_state = m_state;
        field.m_storage = std::move(*storage);
        field.m_lease = std::make_shared<int>(0);
        field.m_layout = *layout;
        field.m_desc = desc;
        return field;
    }
    Result<void> Device::upload(Field &field, std::span<const std::byte> data) {
        if (!m_state) return std::unexpected("compute device is not initialized");
        if (auto entered = m_state->enter(); !entered) return entered;
        if (!field.m_storage || field.m_storage->faulted || field.m_state.lock() != m_state)
            return std::unexpected("upload field is faulted, expired or belongs to another device");
        return m_state->upload(*field.m_storage, field.m_desc, field.m_layout, data);
    }
    Result<void> Device::readback(const Field &field, std::span<std::byte> data) {
        if (!m_state) return std::unexpected("compute device is not initialized");
        if (auto entered = m_state->enter(); !entered) return entered;
        if (!field.m_storage || field.m_storage->faulted || field.m_state.lock() != m_state)
            return std::unexpected(
                "readback field is faulted, expired or belongs to another device");
        return m_state->readback(*field.m_storage, field.m_desc, field.m_layout, data);
    }
    Result<void> Device::copy(const Field &source, Field &target) {
        if (!m_state) return std::unexpected("compute device is not initialized");
        if (auto entered = m_state->enter(); !entered) return entered;
        if (!source.m_storage || !target.m_storage || source.m_storage->faulted ||
            target.m_storage->faulted || source.m_state.lock() != m_state ||
            target.m_state.lock() != m_state)
            return std::unexpected("copy fields are faulted, expired or belong to another device");
        if (&source == &target || source.m_desc != target.m_desc)
            return std::unexpected(
                "copy requires distinct fields of equal type and logical domain");
        return m_state->copy(*source.m_storage, *target.m_storage);
    }
    Result<SampledField> Device::sample(const Field &field) {
        if (!m_state) return std::unexpected("compute device is not initialized");
        if (auto entered = m_state->enter(); !entered)
            return std::unexpected(std::move(entered.error()));
        if (!field.m_storage || field.m_storage->faulted || field.m_state.lock() != m_state)
            return std::unexpected(
                "sampled field is faulted, expired or belongs to another device");
        auto &state = *m_state;
        state.synchronize(state.write_hazard(*field.m_storage, FETCH_BARRIER));
        field.m_storage->access = ++state.serial;
        ++state.stats.samples;
        const auto lanes = field.m_desc.type.lanes;
        SampledField sampled;
        sampled.texture = field.m_storage->name;
        sampled.width = field.m_layout.width;
        sampled.height = field.m_layout.height;
        sampled.physical_width = field.m_layout.width * lanes;
        sampled.lanes = lanes;
        sampled.desc = field.m_desc;
        sampled.m_state = m_state;
        sampled.m_lease = field.m_lease;
        return sampled;
    }
}  // namespace hyprimate::compute

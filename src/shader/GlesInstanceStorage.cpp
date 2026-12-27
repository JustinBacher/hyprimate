#include <algorithm>
#include <bit>
#include <cstdint>
#include <ranges>
#include <utility>

#include "GlesRuntimePrivate.hpp"
#include "GlesState.hpp"
#include "gl/Gles2PixelTransfer.hpp"
#include "gl/Storage.hpp"
#include "shared/ScopeExit.hpp"

namespace hyprimate::shader {
    using namespace gles_detail;

    namespace {
        std::array<std::uint8_t, 16384> zeros_value{};

        bool allocate_depth(GLuint &name, Extent size, std::string &error) {
            const auto previous = integer(GL_RENDERBUFFER_BINDING);
            glGenRenderbuffers(1, &name);
            bool allocated = false;
            if (name) {
                glBindRenderbuffer(GL_RENDERBUFFER, name);
                allocated =
                    gl::allocate_renderbuffer(GL_DEPTH_COMPONENT24, size.width, size.height);
                const auto restored =
                    previous != 0 && glIsRenderbuffer(static_cast<GLuint>(previous)) != GL_TRUE
                        ? 0
                        : previous;
                glBindRenderbuffer(GL_RENDERBUFFER, restored);
            }
            if (!gl_ok(error, "allocating private depth renderbuffer")) return false;
            return allocated || fail(error, "cannot allocate private depth renderbuffer");
        }

        bool detach_depth(GLuint framebuffer, std::string &error) {
            if (!framebuffer || glIsFramebuffer(framebuffer) != GL_TRUE)
                return fail(error, "stale private depth framebuffer");
            // Deletion alone does not release attachments on unbound FBOs.
            const auto previous = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
            const auto restored =
                previous != 0 && glIsFramebuffer(static_cast<GLuint>(previous)) != GL_TRUE
                    ? 0
                    : previous;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, restored);
            return gl_ok(error, "detaching replaced private depth");
        }
    }  // namespace
    Instance::Impl::~Impl() {
        // Drop GL names before CPU/worker teardown, but keep compute fields
        // alive until after it and before releasing the prepared program.
        if (!gpu.armed) return;
        if (owner && owner->armed && owner->owner_context_is_current()) {
            gpu.donate_textures(*owner);
            gpu.release_names();
        } else
            gpu.abandon();
    }

    Instance::Impl::GpuResourceStore::~GpuResourceStore() {
        release_names();
    }

    void Instance::Impl::GpuResourceStore::abandon() noexcept {
        armed = false;
        if (gles2_targets) gles2_targets->abandon();
        // Retire these fields without invalidating siblings on the shared device.
        for (auto &pair : fields)
            for (auto &field : pair.sides) field.abandon();
        fields.clear();
    }

    void Instance::Impl::GpuResourceStore::release_names() noexcept {
        if (!std::exchange(armed, false)) return;
        gles2_targets.reset();
        if (window_depth.framebuffer) glDeleteFramebuffers(1, &window_depth.framebuffer);
        if (window_depth.renderbuffer) glDeleteRenderbuffers(1, &window_depth.renderbuffer);
        if (private_output_framebuffer) glDeleteFramebuffers(1, &private_output_framebuffer);
        if (inventory != 0) glDeleteTextures(1, &inventory);
        inventory = 0;
        if (feedback != 0) {
            glDeleteTransformFeedbacks(1, &feedback);
        }
        if (empty_vao != 0) {
            glDeleteVertexArrays(1, &empty_vao);
        }
        for (const auto &vao : vaos) {
            if (vao.name != 0) {
                glDeleteVertexArrays(1, &vao.name);
            }
            if (vao.index_stream != 0) {
                glDeleteBuffers(1, &vao.index_stream);
            }
        }
        for (const auto &fbo : framebuffers) {
            if (fbo.name != 0) {
                glDeleteFramebuffers(1, &fbo.name);
            }
        }
        for (unsigned i = 0; i < depth_count; ++i) {
            if (depth_attachments[i].name != 0) {
                glDeleteRenderbuffers(1, &depth_attachments[i].name);
            }
        }
        for (const auto &buffer : buffers) {
            if (buffer.names[0] != 0) {
                glDeleteBuffers(static_cast<GLsizei>(buffer.names.size()), buffer.names.data());
            }
        }
        for (const auto &texture : textures) {
            // Deferred textures share one name; GL ignores names already deleted.
            if (texture.names[0] != 0 || texture.names[1] != 0) {
                glDeleteTextures(static_cast<GLsizei>(texture.names.size()), texture.names.data());
            }
        }
    }
    void Instance::Impl::GpuResourceStore::donate_textures(const Program::Impl &program) noexcept {
        const auto &package = program.PACKAGE;
        if (!armed || !package.window_lifecycle || package.continuations.empty()) return;
        for (std::size_t i = 0; i < package.textures.size(); ++i) {
            const auto &desc = package.textures[i];
            if (desc.lifetime != Lifetime::Persistent || desc.first_owner_extent ||
                !desc.image.empty() || (deferred_textures & (std::uint32_t{1} << i)))
                continue;
            auto &pair = textures[i];
            const auto bytes =
                std::uint64_t{pair.size.width} * pair.size.height * pixel_format(desc.format).bytes;
            for (auto &name : pair.names) {
                if (!name || program.spare_bytes + bytes > Program::Impl::MAX_SPARE_BYTES) continue;
                try {
                    program.spares.push_back(
                        {name, pair.size, desc.format, desc.linear, desc.repeat});
                } catch (const std::bad_alloc &) {
                    return;
                }
                program.spare_bytes += bytes;
                name = 0;
            }
        }
    }
    bool Instance::Impl::GpuResourceStore::take_spare(
        const Program::Impl &program, const Texture &desc, Extent size, GLuint &name) noexcept {
        if (desc.lifetime != Lifetime::Persistent) return false;  // Only these are cleared.
        const auto found = std::ranges::find_if(program.spares, [&](const auto &spare) {
            return spare.size == size && spare.format == desc.format &&
                   spare.linear == desc.linear && spare.repeat == desc.repeat;
        });
        if (found == program.spares.end()) return false;
        name = found->name;
        program.spare_bytes -=
            std::uint64_t{size.width} * size.height * pixel_format(desc.format).bytes;
        program.spares.erase(found);
        return true;
    }
    bool Instance::Impl::GpuResourceStore::budget_fits(std::optional<std::uint64_t> limit,
        std::uint64_t owned,
        std::uint64_t assets,
        std::uint64_t ancillary) noexcept {
        if (!limit || owned > *limit || assets > *limit - owned) return false;
        return ancillary <= *limit - owned - assets;
    }

    // The window and its continuations run separate pass groups in separate instances;
    // each creates only the textures its own group touches.
    void Instance::Impl::GpuResourceStore::select_role(
        const Program::Impl &program, std::optional<unsigned> continuation) noexcept {
        const auto &package = program.PACKAGE;
        if (!package.window_lifecycle || package.continuations.empty()) return;
        used_passes = used_textures = used_buffers = used_meshes = 0;
        const auto use = [&](Ref ref) {
            if (ref.kind == ResourceKind::Texture)
                used_textures |= std::uint32_t{1} << ref.index;
            else if (ref.kind == ResourceKind::Buffer)
                used_buffers |= std::uint32_t{1} << ref.index;
            else if (ref.kind == ResourceKind::MeshIndices)
                used_meshes |= std::uint32_t{1} << ref.index;
        };
        for (std::size_t i = 0; i < package.passes.size(); ++i) {
            const auto inside = [i](const ContinuationDeclaration &decl) {
                return i >= decl.begin && i < decl.end;
            };
            const bool used = continuation ? inside(package.continuations[*continuation])
                                           : std::ranges::none_of(package.continuations, inside);
            if (!used) continue;
            used_passes |= std::uint32_t{1} << i;
            for (const auto &binding : package.passes[i].inputs) use(binding.resource);
            for (const auto ref : package.passes[i].outputs) use(ref);
            for (const auto &binding : package.passes[i].blocks) use(binding.resource);
            if (package.passes[i].transform_feedback) use(package.passes[i].feedback);
            if (package.passes[i].mesh >= 0)
                used_meshes |= std::uint32_t{1} << static_cast<unsigned>(package.passes[i].mesh);
        }
        for (auto mask = used_meshes; mask; mask &= mask - 1) {
            const auto &mesh = package.meshes[std::countr_zero(mask)];
            for (const auto &attr : mesh.attributes) use(attr.buffer);
        }
        // Project can hold GPU updates back with run_parameter. Until one runs, every
        // texture they write is transparent, so a cleared 1x1 stand-in samples the same.
        const auto &gpu_update = package.window_lifecycle->gpu_update;
        if (continuation || !gpu_update || !gpu_update->run_parameter ||
            gpu_update->extent_parameters || package.window_lifecycle->worker_version)
            return;
        for (std::size_t i = 0; i < package.passes.size(); ++i) {
            const auto &pass = package.passes[i];
            if (!(used_passes & (std::uint32_t{1} << i)) || pass.outputs.empty() ||
                pass.outputs.front().kind != ResourceKind::Texture)
                continue;
            if (pass.phase != Phase::Update || pass.depth_test != DepthTest::Disabled) {
                deferred_textures = 0;
                return;
            }
            for (const auto ref : pass.outputs)
                if (ref.kind == ResourceKind::Texture &&
                    package.textures[ref.index].lifetime == Lifetime::Persistent)
                    deferred_textures |= std::uint32_t{1} << ref.index;
        }
    }
    bool Instance::Impl::GpuResourceStore::size_storage(
        const Program::Impl &program, std::optional<std::uint64_t> limit, std::string &error) {
        if (!capture.bounded() || !program.limits.viewport_fits(capture.width, capture.height)) {
            return fail(error, "capture dimensions exceed the GLES/bounded extent");
        }
        const auto &package = program.PACKAGE;
        std::uint64_t bytes = 0;
        const auto addBytes = [&](std::uint64_t amount) {
            if (amount > MAX_INSTANCE_BYTES || bytes > MAX_INSTANCE_BYTES - amount) return false;
            bytes += amount;
            return true;
        };
        if (!addBytes(asset_budget_bytes) || !addBytes(ancillary_bytes)) {
            return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        for (std::size_t i = 0; i < package.textures.size(); ++i) {
            const auto &desc = package.textures[i];
            if (!desc.image.empty()) {
                continue;
            }
            if (!(used_textures & (std::uint32_t{1} << i))) continue;
            if (desc.first_owner_extent) {
                first_owner.textures |= std::uint32_t{1} << i;
                first_owner.pixel_bytes +=
                    pixel_format(desc.format).bytes * (desc.ping_pong ? 2U : 1U);
                continue;
            }
            const auto size = texture_extent(desc.size, capture);
            if (!size.bounded() || size.width > static_cast<unsigned>(program.limits.texture) ||
                size.height > static_cast<unsigned>(program.limits.texture)) {
                return fail(
                    error, "texture dimensions exceed the GLES/bounded extent: " + desc.name);
            }
            textures[i].size = size;
            const auto amount =
                std::uint64_t{size.width} * size.height * pixel_format(desc.format).bytes;
            if (!addBytes(amount * (desc.ping_pong ? 2U : 1U)))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        if (first_owner.textures) {
            const auto indices = *package.window_lifecycle->gpu_update->extent_parameters;
            const auto width = static_cast<std::uint64_t>(package.parameters[indices[0]].maximum);
            const auto height = static_cast<std::uint64_t>(package.parameters[indices[1]].maximum);
            first_owner.reserved_bytes =
                std::min(width * height, MAX_PIXELS) * first_owner.pixel_bytes;
            if (!addBytes(first_owner.reserved_bytes))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        fields.resize(package.fields.size());
        if (!fields.empty() && !program.compute_device) {
            return fail(error, "field storage requires a prepared compute device");
        }
        for (std::size_t i = 0; i < package.fields.size(); ++i) {
            const auto &desc = package.fields[i];
            auto domain = desc.domain.value_or(compute::Domain{});
            if (desc.scale) {
                const auto size =
                    texture_extent(Size{.scale = {*desc.scale, *desc.scale}}, capture);
                domain = {size.width, size.height, 1};
            }
            auto &field = fields[i];
            field.descriptor = {desc.type, domain};
            const auto &caps = program.compute_device->capabilities();
            const auto layout = compute::field_layout(
                field.descriptor, caps.width, caps.height, caps.max_field_bytes);
            if (!layout) return fail(error, "field '" + desc.name + "': " + layout.error());
            const auto sides = desc.ping_pong ? 2U : 1U;
            if (layout->storage_bytes > MAX_INSTANCE_BYTES / sides ||
                !addBytes(static_cast<std::uint64_t>(layout->storage_bytes) * sides))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        for (const auto &pass : package.passes) {
            if (pass.kernel.empty() || pass.outputs.empty()) continue;
            const auto domain = fields[pass.outputs.front().index].descriptor.domain;
            if (std::ranges::any_of(pass.outputs,
                    [&](Ref ref) { return fields[ref.index].descriptor.domain != domain; })) {
                return fail(error, "incompatible compute output domains: " + pass.name);
            }
        }
        for (std::size_t i = 0; i < package.buffers.size(); ++i) {
            if (!(used_buffers & (std::uint32_t{1} << i))) continue;
            const auto &buffer = package.buffers[i];
            const auto sides = buffer.ping_pong ? 2U : 1U;
            if (buffer.bytes > MAX_INSTANCE_BYTES / sides ||
                !addBytes(static_cast<std::uint64_t>(buffer.bytes) * sides))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        for (std::size_t i = 0; i < package.meshes.size(); ++i) {
            if (!(used_meshes & (std::uint32_t{1} << i))) continue;
            const auto &mesh = package.meshes[i];
            if (mesh.index_stream && !addBytes(mesh.index_stream->bytes()))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        GLint max_renderbuffer = 0;
        for (std::size_t i = 0; i < package.passes.size(); ++i) {
            const auto &pass = package.passes[i];
            const auto &outputs = pass.outputs;
            if (outputs.empty()) continue;
            if (!(used_passes & (std::uint32_t{1} << i))) continue;
            const bool output = outputs.front().kind == ResourceKind::Output;
            if (output &&
                (pass.depth_test == DepthTest::Disabled ||
                    (package.window_lifecycle && (package.continuations.empty() ||
                                                     i < package.continuations.front().begin))))
                continue;
            if (!output && outputs.front().kind != ResourceKind::Texture) continue;
            if (!output && package.textures[outputs.front().index].first_owner_extent) {
                first_owner.framebuffers |= std::uint32_t{1} << i;
                continue;
            }
            const auto size = output ? Extent{} : textures[outputs.front().index].size;
            if (!output && (!program.limits.viewport_fits(size.width, size.height) ||
                               std::ranges::any_of(outputs,
                                   [&](Ref ref) { return textures[ref.index].size != size; })))
                return fail(error, "incompatible GLES output dimensions: " + pass.name);
            if (!output) framebuffers[i].size = size;
            if (pass.depth_test == DepthTest::Disabled) continue;
            if (!output) {
                if (max_renderbuffer == 0) max_renderbuffer = integer(GL_MAX_RENDERBUFFER_SIZE);
                if (max_renderbuffer <= 0 || size.width > static_cast<unsigned>(max_renderbuffer) ||
                    size.height > static_cast<unsigned>(max_renderbuffer))
                    return fail(
                        error, "depth dimensions exceed the GLES renderbuffer limit: " + pass.name);
            }
            const bool named = pass.depth_attachment.has_value();
            const std::string_view group = named ? pass.depth_attachment->name : std::string_view{};
            unsigned index = 0;
            while (index < depth_count && (depth_attachments[index].named != named ||
                                              (named ? depth_attachments[index].group != group
                                                     : depth_attachments[index].size != size)))
                ++index;
            if (index == depth_count) {
                depth_attachments[index].named = named;
                depth_attachments[index].group = group;
                depth_attachments[index].output_only = output;
                ++depth_count;
            }
            auto &depth = depth_attachments[index];
            if (!output) {
                if (depth.size.width && depth.size != size)
                    return fail(error,
                        "named depth attachment has incompatible color extents: " +
                            std::string(group));
                if (!depth.size.width) {
                    if (!addBytes(std::uint64_t{size.width} * size.height * 4))
                        return fail(error, "shader instance exceeds its 128 MiB storage budget");
                    depth.size = size;
                }
                depth.output_only = false;
            }
            framebuffers[i].depth_index = index;
        }
        if (!budget_fits(limit, bytes, 0, 0))
            return fail(error, "shader instance exceeds its 128 MiB storage budget");
        return true;
    }
    bool Instance::Impl::GpuResourceStore::owns_texture(GLuint name) const {
        if (inventory != 0 && name == inventory) return true;
        return std::ranges::any_of(textures, [name](const TexturePair &pair) {
            return pair.names[0] == name || pair.names[1] == name;
        });
    }
    bool Instance::Impl::GpuResourceStore::upload_inventory(
        std::span<const std::array<float, 4>> texels, std::string &error) {
        const auto rows = texels.size() / 4;
        GLint max_size = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
        if (texels.empty() || texels.size() % 4 != 0 || rows > static_cast<std::size_t>(max_size)) {
            error = "workspace inventory cannot be represented by this GL context";
            return false;
        }
        if (inventory == 0) glGenTextures(1, &inventory);
        if (inventory == 0) {
            error = "workspace inventory texture allocation failed";
            return false;
        }
        // The compositor may leave an unpack buffer or row layout of its own bound.
        const gl::Gles2ClientPixelTransfer transfer{
            gl::current_pixel_transfer_caps(), gl::Gles2ClientPixelTransfer::Direction::Unpack};
        const auto previous = static_cast<GLuint>(integer(GL_TEXTURE_BINDING_2D));
        glBindTexture(GL_TEXTURE_2D, inventory);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA32F,
            4,
            static_cast<GLsizei>(rows),
            0,
            GL_RGBA,
            GL_FLOAT,
            texels.data());
        glBindTexture(GL_TEXTURE_2D, previous);
        inventory_rows = static_cast<unsigned>(rows);
        return gl_ok(error, "uploading workspace inventory");
    }

    GLuint Instance::Impl::GpuResourceStore::texture(
        Ref ref, const Source &source, const std::array<GLuint, MAX_TEXTURES> &assets) const {
        if (ref.kind == ResourceKind::Source) return source.texture;
        if (ref.kind == ResourceKind::Destination) return source.destination_texture;
        if (ref.kind == ResourceKind::LowerScene) return source.lower_scene;
        if (ref.kind == ResourceKind::WorkspaceInventory) return inventory;
        if (ref.kind == ResourceKind::WorkspaceView) {
            const auto name = source.workspace_views[ref.index];
            if (name || ref.index < WORKSPACE_CURRENT_VIEW_COUNT) return name;
            // The lease was validated before the first draw. An absent
            // history bank denotes the current generation of this role.
            return source.workspace_views[ref.index - WORKSPACE_CURRENT_VIEW_COUNT];
        }
        if (ref.kind == ResourceKind::Original || ref.kind == ResourceKind::Processed ||
            ref.kind == ResourceKind::EnvironmentState || ref.kind == ResourceKind::Disturbances)
            return environmental_texture(ref.kind, source.environment);
        if (ref.kind != ResourceKind::Texture) return 0;
        if (assets[ref.index] != 0) return assets[ref.index];
        return textures[ref.index].name(ref.side);
    }
    compute::Field &Instance::Impl::GpuResourceStore::field(Ref ref) {
        auto &pair = fields[ref.index];
        return pair.sides[pair.read ^ static_cast<unsigned>(ref.side == Side::Write)];
    }
    GLuint Instance::Impl::GpuResourceStore::buffer(Ref ref) const {
        const auto &pair = buffers[ref.index];
        return pair.names[pair.read ^ static_cast<unsigned>(ref.side == Side::Write)];
    }
    void Instance::Impl::GpuResourceStore::configure_mesh(
        const Program::Impl &program, unsigned index, bool create) {
        const auto &mesh = program.PACKAGE.meshes[index];
        auto &vao = vaos[index];
        glBindVertexArray(vao.name);
        if (create) {
            const auto elements = mesh.index_stream ? vao.index_stream : program.elements[index];
            if (elements != 0) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, elements);
        }
        for (std::size_t i = 0; i < mesh.attributes.size(); ++i) {
            const auto &attr = mesh.attributes[i];
            const auto name = buffer(attr.buffer);
            if (vao.attached[i] == name) {
                continue;
            }
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glVertexAttribPointer(attr.location,
                attr.components,
                GL_FLOAT,
                GL_FALSE,
                attr.stride,
                reinterpret_cast<const void *>(static_cast<std::uintptr_t>(attr.offset)));
            if (create) {
                glEnableVertexAttribArray(attr.location);
                glVertexAttribDivisor(attr.location, attr.divisor);
            }
            vao.attached[i] = name;
        }
    }
    void Instance::Impl::GpuResourceStore::attach_outputs(DrawFramebuffer &fbo,
        const Pass &pass,
        const std::array<TexturePair, MAX_TEXTURES> &storage) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo.name);
        for (std::size_t i = 0; i < pass.outputs.size(); ++i) {
            const auto name = storage[pass.outputs[i].index].name(pass.outputs[i].side);
            if (fbo.attached[i] != name) {
                glFramebufferTexture2D(
                    GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, name, 0);
                fbo.attached[i] = name;
            }
        }
    }
    bool Instance::Impl::GpuResourceStore::prepare_framebuffer(DrawFramebuffer &fbo,
        const Pass &pass,
        const std::array<TexturePair, MAX_TEXTURES> &storage,
        GLuint depth,
        std::string &error) {
        glGenFramebuffers(1, &fbo.name);
        if (fbo.name == 0) return fail(error, "cannot create shader output framebuffer");
        attach_outputs(fbo, pass, storage);
        if (depth) {
            glFramebufferRenderbuffer(
                GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        }
        std::array<GLenum, MAX_TEXTURES> slots;
        for (std::size_t j = 0; j < pass.outputs.size(); ++j) slots[j] = GL_COLOR_ATTACHMENT0 + j;
        glDrawBuffers(static_cast<GLsizei>(pass.outputs.size()), slots.data());
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            return fail(
                error, "incomplete shader framebuffer (unsupported GLES format/MRT): " + pass.name);
        return true;
    }
    bool Instance::Impl::GpuResourceStore::clear_texture(PrepareState &saved,
        GLuint name,
        PixelFormat format,
        Extent size,
        Statistics &stats,
        std::string &error) {
        if (saved.zero_framebuffer == 0) {
            glGenFramebuffers(1, &saved.zero_framebuffer);
            if (saved.zero_framebuffer == 0) {
                return fail(error, "cannot create texture initialization framebuffer");
            }
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, saved.zero_framebuffer);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, name, 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            glClearBufferfv(GL_COLOR, 0, TRANSPARENT.data());
        } else {
            // A legal sampled floating-point format need not be color-renderable.
            const auto row = std::size_t{size.width} * format.bytes;
            if (row > zeros_value.size()) {
                for (unsigned y = 0; y < size.height; ++y) {
                    for (std::size_t x = 0; x < row;) {
                        const auto bytes = std::min(zeros_value.size(), row - x);
                        glTexSubImage2D(GL_TEXTURE_2D,
                            0,
                            GLint(x / format.bytes),
                            GLint(y),
                            GLsizei(bytes / format.bytes),
                            1,
                            format.layout,
                            format.type,
                            zeros_value.data());
                        stats.upload_bytes += bytes;
                        x += bytes;
                    }
                }
            } else if (row) {
                const auto batch = static_cast<unsigned>(zeros_value.size() / row);
                for (unsigned y = 0; y < size.height;) {
                    const auto rows = std::min(batch, size.height - y);
                    glTexSubImage2D(GL_TEXTURE_2D,
                        0,
                        0,
                        y,
                        size.width,
                        rows,
                        format.layout,
                        format.type,
                        zeros_value.data());
                    stats.upload_bytes += row * rows;
                    y += rows;
                }
            }
        }
        return gl_ok(error, "zeroing persistent texture");
    }
    bool Instance::Impl::GpuResourceStore::resize_window_raster(const Program::Impl &program,
        Extent size,
        std::optional<std::uint64_t> limit,
        Statistics &stats,
        std::string &error,
        std::uint64_t scratch_bytes,
        Extent depth_size) {
        if (!size.bounded() || !program.limits.viewport_fits(size.width, size.height))
            return fail(error, "capture dimensions exceed the GLES/bounded extent");
        const auto &package = program.PACKAGE;
        std::uint32_t changed = 0, outputs = 0;
        std::uint64_t old_bytes = 0, new_bytes = 0;
        const auto add = [](std::uint64_t &total, std::uint64_t amount) {
            if (amount > MAX_INSTANCE_BYTES || total > MAX_INSTANCE_BYTES - amount) return false;
            total += amount;
            return true;
        };
        std::array<Extent, MAX_TEXTURES> sizes{};
        if (size != capture) {
            for (std::size_t i = 0; i < package.fields.size(); ++i) {
                const auto &desc = package.fields[i];
                if (!desc.scale) continue;
                const auto next = texture_extent(Size{.scale = {*desc.scale, *desc.scale}}, size);
                const auto domain = fields[i].descriptor.domain;
                if (next.width != domain.x || next.height != domain.y)
                    return fail(error, "window lifecycle storage cannot be resized");
            }
            for (std::size_t i = 0; i < package.textures.size(); ++i) {
                const auto &desc = package.textures[i];
                if (!desc.image.empty() || desc.first_owner_extent ||
                    !(used_textures & (std::uint32_t{1} << i)))
                    continue;
                const auto next = texture_extent(desc.size, size);
                if (next == textures[i].size) continue;
                if (desc.lifetime != Lifetime::Transient || desc.ping_pong || !fields.empty() ||
                    !program.compute_kernels.empty() || first_owner.textures)
                    return fail(error, "window lifecycle storage cannot be resized");
                if (!next.bounded() || next.width > static_cast<unsigned>(program.limits.texture) ||
                    next.height > static_cast<unsigned>(program.limits.texture))
                    return fail(
                        error, "texture dimensions exceed the GLES/bounded extent: " + desc.name);
                sizes[i] = next;
                changed |= std::uint32_t{1} << i;
                const auto pixelBytes = pixel_format(desc.format).bytes;
                if (!add(old_bytes,
                        std::uint64_t{textures[i].size.width} * textures[i].size.height *
                            pixelBytes) ||
                    !add(new_bytes, std::uint64_t{next.width} * next.height * pixelBytes))
                    return fail(error, "shader instance exceeds its 128 MiB storage budget");
            }
        }
        const auto changedTexture = [&](Ref ref) {
            return ref.kind == ResourceKind::Texture && (changed & (std::uint32_t{1} << ref.index));
        };
        if (changed)
            for (const auto &pass : package.passes) {
                if (pass.phase == Phase::Render) continue;
                if (std::ranges::any_of(pass.outputs, changedTexture) ||
                    std::ranges::any_of(pass.inputs,
                        [&](const Binding &binding) { return changedTexture(binding.resource); }))
                    return fail(error, "window lifecycle storage cannot be resized");
            }

        std::array<DepthAttachment, MAX_PASSES> depths{};
        std::array<unsigned, MAX_PASSES> indices{};
        indices.fill(MAX_PASSES);
        unsigned count = 0;
        GLint max_renderbuffer = 0;
        if (changed)
            for (std::size_t i = 0; i < package.passes.size(); ++i) {
                const auto &pass = package.passes[i];
                if (pass.outputs.empty() || pass.outputs.front().kind != ResourceKind::Texture ||
                    !framebuffers[i].name)
                    continue;
                const auto outputSize = [&](Ref ref) {
                    return changedTexture(ref) ? sizes[ref.index] : textures[ref.index].size;
                };
                const auto extent = outputSize(pass.outputs.front());
                if (!program.limits.viewport_fits(extent.width, extent.height) ||
                    std::ranges::any_of(
                        pass.outputs, [&](Ref ref) { return outputSize(ref) != extent; }))
                    return fail(error, "incompatible GLES output dimensions: " + pass.name);
                if (std::ranges::any_of(pass.outputs, changedTexture))
                    outputs |= std::uint32_t{1} << i;
                if (framebuffers[i].depth_index == MAX_PASSES) continue;
                if (!max_renderbuffer) max_renderbuffer = integer(GL_MAX_RENDERBUFFER_SIZE);
                if (!extent.bounded() || max_renderbuffer <= 0 ||
                    extent.width > static_cast<unsigned>(max_renderbuffer) ||
                    extent.height > static_cast<unsigned>(max_renderbuffer))
                    return fail(
                        error, "depth dimensions exceed the GLES renderbuffer limit: " + pass.name);
                const bool named = pass.depth_attachment.has_value();
                const std::string_view group =
                    named ? pass.depth_attachment->name : std::string_view{};
                unsigned index = 0;
                while (index < count &&
                       (depths[index].named != named ||
                           (named ? depths[index].group != group : depths[index].size != extent)))
                    ++index;
                if (index < count && depths[index].size != extent)
                    return fail(error,
                        "named depth attachment has incompatible color extents: " +
                            std::string(group));
                if (index == count) {
                    depths[count].size = extent;
                    depths[count].named = named;
                    depths[count].group = group;
                    ++count;
                }
                indices[i] = index;
            }

        std::array<bool, MAX_PASSES> reused{}, created{};
        if (changed) {
            for (unsigned i = 0; i < count; ++i) {
                auto &next = depths[i];
                for (unsigned j = 0; j < depth_count; ++j) {
                    const auto &old = depth_attachments[j];
                    if (!reused[j] && old.named == next.named && old.size == next.size &&
                        (!next.named || old.group == next.group)) {
                        next.name = old.name;
                        reused[j] = true;
                        break;
                    }
                }
                if (!next.name &&
                    !add(new_bytes, std::uint64_t{next.size.width} * next.size.height * 4))
                    return fail(error, "shader instance exceeds its 128 MiB storage budget");
            }
            for (unsigned i = 0; i < depth_count; ++i) {
                if (!reused[i] && !add(old_bytes,
                                      std::uint64_t{depth_attachments[i].size.width} *
                                          depth_attachments[i].size.height * 4))
                    return fail(error, "shader instance exceeds its 128 MiB storage budget");
            }
            for (std::size_t i = 0; i < package.passes.size(); ++i) {
                if (indices[i] != MAX_PASSES &&
                    depths[indices[i]].name != depth_attachments[framebuffers[i].depth_index].name)
                    outputs |= std::uint32_t{1} << i;
            }
        }
        const auto owned = owned_budget_bytes(stats.allocated_bytes);
        const auto ancillary = std::max<std::uint64_t>(ancillary_bytes, scratch_bytes);
        // A window instance is budgeted for what it holds afterwards. The objects a
        // resize replaces live until their successors exist, so that momentary
        // peak may also use the window headroom.
        const bool windowed = package.window_lifecycle.has_value();
        const auto kept = windowed ? owned - old_bytes : owned;
        const auto peakLimit =
            limit && windowed ? std::optional{*limit + WINDOW_HEADROOM_BYTES} : limit;
        if (new_bytes > MAX_INSTANCE_BYTES || kept > MAX_INSTANCE_BYTES - new_bytes ||
            !budget_fits(limit, kept + new_bytes, asset_budget_bytes, ancillary) ||
            !budget_fits(peakLimit, owned + new_bytes, asset_budget_bytes, ancillary))
            return fail(error, "shader instance exceeds its 128 MiB storage budget");
        if (depth_size.width || depth_size.height) {
            const auto currentDepth = WindowOutputDepth::bytes(window_depth.size);
            const auto nextDepth = WindowOutputDepth::bytes(depth_size);
            const auto retained = owned - old_bytes - currentDepth;
            if (nextDepth > MAX_INSTANCE_BYTES || retained > MAX_INSTANCE_BYTES - nextDepth ||
                new_bytes > MAX_INSTANCE_BYTES - retained - nextDepth ||
                !budget_fits(
                    limit, retained + nextDepth + new_bytes, asset_budget_bytes, ancillary))
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        }
        if (!changed) {
            capture = size;
            return true;
        }

        // Retiring a caller-bound private object would invalidate restored bindings.
        const auto draw = static_cast<GLuint>(integer(GL_DRAW_FRAMEBUFFER_BINDING));
        const auto read = static_cast<GLuint>(integer(GL_READ_FRAMEBUFFER_BINDING));
        const auto renderbuffer = static_cast<GLuint>(integer(GL_RENDERBUFFER_BINDING));
        for (auto mask = outputs; mask; mask &= mask - 1) {
            const auto name = framebuffers[std::countr_zero(mask)].name;
            if (name == draw || name == read)
                return fail(error, "cannot resize bound shader framebuffer");
        }
        for (unsigned i = 0; i < depth_count; ++i)
            if (!reused[i] && depth_attachments[i].name == renderbuffer)
                return fail(error, "cannot resize bound shader depth renderbuffer");
        const auto active = integer(GL_ACTIVE_TEXTURE);
        bool bound_texture = false;
        for (GLint unit = 0; unit < program.limits.samplers && !bound_texture; ++unit) {
            glActiveTexture(GL_TEXTURE0 + unit);
            const auto texture = static_cast<GLuint>(integer(GL_TEXTURE_BINDING_2D));
            for (auto mask = changed; mask; mask &= mask - 1) {
                if (textures[std::countr_zero(mask)].names[0] == texture) {
                    bound_texture = true;
                    break;
                }
            }
        }
        glActiveTexture(static_cast<GLenum>(active));
        if (!gl_ok(error, "restoring caller texture unit after window resize validation"))
            return false;
        if (bound_texture) return fail(error, "cannot resize bound shader texture");

        auto candidate_textures = textures;
        std::array<DrawFramebuffer, MAX_PASSES> candidate_framebuffers{};
        const hyprimate::ScopeExit releaseCandidates{[&]() noexcept {
            for (auto mask = outputs; mask; mask &= mask - 1) {
                const auto name = candidate_framebuffers[std::countr_zero(mask)].name;
                if (name) glDeleteFramebuffers(1, &name);
            }
            for (unsigned i = 0; i < MAX_PASSES; ++i)
                if (created[i] && depths[i].name) glDeleteRenderbuffers(1, &depths[i].name);
            for (auto mask = changed; mask; mask &= mask - 1) {
                const auto name = candidate_textures[std::countr_zero(mask)].names[0];
                if (name) glDeleteTextures(1, &name);
            }
        }};
        for (auto mask = changed; mask; mask &= mask - 1)
            candidate_textures[std::countr_zero(mask)] = {};
        {
            const PrepareState saved(program.color);
            const auto previousRenderbuffer = integer(GL_RENDERBUFFER_BINDING);
            const hyprimate::ScopeExit restoreRenderbuffer{
                [&]() noexcept { glBindRenderbuffer(GL_RENDERBUFFER, previousRenderbuffer); }};
            for (auto mask = changed; mask; mask &= mask - 1) {
                const auto i = std::countr_zero(mask);
                auto &pair = candidate_textures[i];
                pair.size = sizes[i];
                texture_storage(pair.names[0], package.textures[i], pair.size);
                if (!gl_ok(error, "allocating resized window texture")) return false;
                if (!pair.names[0]) return fail(error, "cannot create resized window texture");
            }
            for (unsigned i = 0; i < count; ++i) {
                auto &depth = depths[i];
                if (depth.name) continue;
                glGenRenderbuffers(1, &depth.name);
                created[i] = depth.name != 0;
                if (!depth.name) return fail(error, "cannot create depth renderbuffer");
                glBindRenderbuffer(GL_RENDERBUFFER, depth.name);
                glRenderbufferStorage(
                    GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, depth.size.width, depth.size.height);
                if (!gl_ok(error, "allocating resized depth renderbuffer")) return false;
            }
            for (auto mask = outputs; mask; mask &= mask - 1) {
                const auto i = std::countr_zero(mask);
                auto &fbo = candidate_framebuffers[i];
                fbo.size = candidate_textures[package.passes[i].outputs.front().index].size;
                fbo.depth_index = indices[i];
                const auto depth = indices[i] == MAX_PASSES ? 0 : depths[indices[i]].name;
                if (!prepare_framebuffer(fbo, package.passes[i], candidate_textures, depth, error))
                    return false;
            }
            if (!gl_ok(error, "preparing resized window storage")) return false;
        }
        if (!gl_ok(error, "restoring caller state after window resize")) return false;
        for (auto mask = outputs; mask; mask &= mask - 1) {
            const auto i = std::countr_zero(mask);
            std::swap(framebuffers[i], candidate_framebuffers[i]);
        }
        for (std::size_t i = 0; i < package.passes.size(); ++i)
            if (indices[i] != MAX_PASSES) framebuffers[i].depth_index = indices[i];
        for (auto mask = changed; mask; mask &= mask - 1) {
            const auto i = std::countr_zero(mask);
            std::swap(textures[i], candidate_textures[i]);
            count_storage(stats,
                std::size_t{sizes[i].width} * sizes[i].height *
                    pixel_format(package.textures[i].format).bytes);
        }
        // Old FBOs must release their attachments before old depth names are deleted.
        for (auto mask = outputs; mask; mask &= mask - 1) {
            auto &name = candidate_framebuffers[std::countr_zero(mask)].name;
            if (name) glDeleteFramebuffers(1, &name);
            name = 0;
        }
        for (unsigned i = 0; i < depth_count; ++i)
            if (!reused[i] && depth_attachments[i].name)
                glDeleteRenderbuffers(1, &depth_attachments[i].name);
        for (unsigned i = 0; i < count; ++i) {
            if (created[i])
                count_storage(stats, std::size_t{depths[i].size.width} * depths[i].size.height * 4);
            created[i] = false;
        }
        depth_attachments = depths;
        depth_count = count;
        retired_raster_bytes += old_bytes;
        capture = size;
        return true;
    }
    bool Instance::Impl::GpuResourceStore::allocate_first_owner(
        const Program::Impl &program, Extent size, Statistics &stats, std::string &error) {
        if (!size.bounded() || size.width > static_cast<unsigned>(program.limits.texture) ||
            size.height > static_cast<unsigned>(program.limits.texture) ||
            !program.limits.viewport_fits(size.width, size.height))
            return fail(error, "first-owner texture dimensions exceed the GLES/bounded extent");
        const auto bytes = std::uint64_t{size.width} * size.height * first_owner.pixel_bytes;
        if (bytes > first_owner.reserved_bytes)
            return fail(error, "first-owner texture dimensions exceed the reserved storage budget");

        std::array<TexturePair, MAX_TEXTURES> candidate_textures{};
        std::array<DrawFramebuffer, MAX_PASSES> candidate_framebuffers{};
        const hyprimate::ScopeExit releaseCandidates{[&]() noexcept {
            for (const auto &fbo : candidate_framebuffers)
                if (fbo.name) glDeleteFramebuffers(1, &fbo.name);
            for (const auto &pair : candidate_textures)
                if (pair.names[0] || pair.names[1])
                    glDeleteTextures(static_cast<GLsizei>(pair.names.size()), pair.names.data());
        }};
        const auto &package = program.PACKAGE;
        {
            PrepareState saved(program.color);
            for (auto mask = first_owner.textures; mask; mask &= mask - 1) {
                const auto i = std::countr_zero(mask);
                const auto &desc = package.textures[i];
                auto &pair = candidate_textures[i];
                pair.size = size;
                const auto format = pixel_format(desc.format);
                for (unsigned side = 0; side < (desc.ping_pong ? 2U : 1U); ++side) {
                    auto &name = pair.names[side];
                    texture_storage(name, desc, size);
                    if (!gl_ok(error, "allocating first-owner texture")) return false;
                    if (!name) return fail(error, "cannot create first-owner texture");
                    if (!clear_texture(saved, name, format, size, stats, error)) return false;
                }
            }
            for (auto mask = first_owner.framebuffers; mask; mask &= mask - 1) {
                const auto i = std::countr_zero(mask);
                auto &fbo = candidate_framebuffers[i];
                fbo.size = size;
                if (!prepare_framebuffer(fbo,
                        package.passes[i],
                        candidate_textures,
                        fbo.depth_index == MAX_PASSES ? 0 : depth_attachments[fbo.depth_index].name,
                        error))
                    return false;
            }
            if (!gl_ok(error, "preparing first-owner storage")) return false;
        }
        if (!gl_ok(error, "restoring caller state after first-owner storage")) return false;
        for (auto mask = first_owner.textures; mask; mask &= mask - 1) {
            const auto i = std::countr_zero(mask);
            const auto &desc = package.textures[i];
            textures[i] = candidate_textures[i];
            candidate_textures[i].names = {};
            const auto sideBytes =
                std::size_t{size.width} * size.height * pixel_format(desc.format).bytes;
            count_storage(stats, sideBytes);
            if (desc.ping_pong) count_storage(stats, sideBytes);
        }
        for (auto mask = first_owner.framebuffers; mask; mask &= mask - 1) {
            const auto i = std::countr_zero(mask);
            framebuffers[i] = candidate_framebuffers[i];
            candidate_framebuffers[i].name = 0;
        }
        first_owner.reserved_bytes = 0;
        first_owner.textures = first_owner.framebuffers = 0;
        return true;
    }
    bool Instance::Impl::GpuResourceStore::prepare_output_depth(Extent size,
        std::uint64_t ancillary,
        std::uint32_t groups,
        std::optional<std::uint64_t> limit,
        Statistics &stats,
        std::string &error) {
        const auto maximum = integer(GL_MAX_RENDERBUFFER_SIZE);
        if (!size.bounded() || maximum <= 0 || size.width > static_cast<unsigned>(maximum) ||
            size.height > static_cast<unsigned>(maximum))
            return fail(error, "private output depth exceeds the GLES renderbuffer limit");
        auto bytes = owned_budget_bytes(stats.allocated_bytes);
        for (unsigned i = 0; i < depth_count; ++i) {
            const auto &depth = depth_attachments[i];
            if ((groups & (std::uint32_t{1} << i)) == 0) continue;
            if (!depth.output_only && depth.size != size)
                return fail(error, "named output depth has incompatible color extent");
            if (depth.output_only && depth.size != size) {
                bytes -= std::uint64_t{depth.size.width} * depth.size.height * 4;
                bytes += std::uint64_t{size.width} * size.height * 4;
            }
        }
        if (!budget_fits(limit, bytes, asset_budget_bytes, ancillary))
            return fail(error, "private output depth exceeds the shader storage budget");
        std::array<GLuint, MAX_PASSES> candidate_names{};
        const hyprimate::ScopeExit releaseCandidates{[&]() noexcept {
            for (const auto name : candidate_names)
                if (name) glDeleteRenderbuffers(1, &name);
        }};
        bool replacing = false;
        for (unsigned i = 0; i < depth_count; ++i) {
            const auto &depth = depth_attachments[i];
            if ((groups & (std::uint32_t{1} << i)) == 0 || !depth.output_only || depth.size == size)
                continue;
            if (depth.name && depth.name == static_cast<GLuint>(integer(GL_RENDERBUFFER_BINDING)))
                return fail(error, "cannot resize bound shader depth renderbuffer");
            if (!allocate_depth(candidate_names[i], size, error)) return false;
            replacing |= depth.name != 0;
        }
        if (!private_output_framebuffer) {
            glGenFramebuffers(1, &private_output_framebuffer);
            if (!gl_ok(error, "creating private output framebuffer")) return false;
            if (!private_output_framebuffer)
                return fail(error, "cannot create private output framebuffer");
        }
        if (replacing && !detach_depth(private_output_framebuffer, error)) return false;
        for (unsigned i = 0; i < depth_count; ++i) {
            if (!candidate_names[i]) continue;
            auto &depth = depth_attachments[i];
            std::swap(candidate_names[i], depth.name);
            retired_depth_bytes += WindowOutputDepth::bytes(depth.size);
            depth.size = size;
            count_storage(stats, WindowOutputDepth::bytes(size));
        }
        return true;
    }
    bool Instance::Impl::GpuResourceStore::prepare_window_depth(Extent size,
        std::optional<std::uint64_t> limit,
        std::uint64_t ancillary,
        Statistics &stats,
        std::string &error) {
        if (!size.bounded())
            return fail(error, "window output depth exceeds the GLES renderbuffer limit");
        const auto owned = owned_budget_bytes(stats.allocated_bytes);
        const auto currentDepth = WindowOutputDepth::bytes(window_depth.size);
        const auto retained = owned > currentDepth ? owned - currentDepth : std::uint64_t{0};
        const auto fitsDepth = [&](Extent candidate) {
            if (!candidate.bounded()) return false;
            const auto candidateDepth = WindowOutputDepth::bytes(candidate);
            return candidateDepth <= MAX_INSTANCE_BYTES &&
                   retained <= MAX_INSTANCE_BYTES - candidateDepth &&
                   budget_fits(limit,
                       retained + candidateDepth,
                       asset_budget_bytes,
                       std::max<std::uint64_t>(ancillary_bytes, ancillary));
        };
        if (!fitsDepth(size))
            return fail(error, "window output depth exceeds the shader storage budget");
        if (window_depth.renderbuffer && window_depth.size.width >= size.width &&
            window_depth.size.height >= size.height && fitsDepth(window_depth.size))
            return true;
        const auto maxRenderbuffer = integer(GL_MAX_RENDERBUFFER_SIZE);
        if (maxRenderbuffer <= 0 || size.width > static_cast<unsigned>(maxRenderbuffer) ||
            size.height > static_cast<unsigned>(maxRenderbuffer))
            return fail(error, "window output depth exceeds the GLES renderbuffer limit");
        // GLES3 renders to the intersection of attached dimensions, so
        // alternating clipped canvas sizes can reuse depth storage. The
        // private color extent is not changed by this capacity rounding.
        constexpr unsigned granularity = 32;
        const auto roundUp = [](unsigned value) {
            return (value + granularity - 1) / granularity * granularity;
        };
        const Extent capacity{.width = roundUp(std::max(size.width, window_depth.size.width)),
            .height = roundUp(std::max(size.height, window_depth.size.height))};
        if (capacity.width <= static_cast<unsigned>(maxRenderbuffer) &&
            capacity.height <= static_cast<unsigned>(maxRenderbuffer) && fitsDepth(capacity))
            size = capacity;
        if (window_depth.renderbuffer &&
            window_depth.renderbuffer == static_cast<GLuint>(integer(GL_RENDERBUFFER_BINDING)))
            return fail(error, "cannot resize bound shader depth renderbuffer");
        GLuint candidate_name = 0;
        const hyprimate::ScopeExit releaseCandidate{[&]() noexcept {
            if (candidate_name) glDeleteRenderbuffers(1, &candidate_name);
        }};
        if (!allocate_depth(candidate_name, size, error)) return false;
        if (!window_depth.framebuffer) {
            glGenFramebuffers(1, &window_depth.framebuffer);
            if (!gl_ok(error, "creating window output framebuffer")) return false;
            if (!window_depth.framebuffer)
                return fail(error, "cannot create window output framebuffer");
        }
        if (window_depth.renderbuffer && !detach_depth(window_depth.framebuffer, error))
            return false;
        std::swap(candidate_name, window_depth.renderbuffer);
        retired_depth_bytes += WindowOutputDepth::bytes(window_depth.size);
        window_depth.size = size;
        count_storage(stats, WindowOutputDepth::bytes(size));
        return true;
    }
    bool Instance::Impl::GpuResourceStore::allocate(const Program::Impl &program,
        std::optional<std::uint64_t> limit,
        Statistics &stats,
        std::string &error) {
        if (!size_storage(program, limit, error)) {
            return false;
        }
        const auto &package = program.PACKAGE;
        PrepareState saved(program.color);
        saved_draw_buffers.resize(static_cast<std::size_t>(program.limits.draw_buffers));
        for (std::size_t i = 0; i < package.fields.size(); ++i) {
            auto &pair = fields[i];
            const auto sides = package.fields[i].ping_pong ? 2U : 1U;
            for (unsigned side = 0; side < sides; ++side) {
                const auto before = program.compute_device->statistics();
                auto field = program.compute_device->allocate(pair.descriptor);
                if (field && !package.fields[i].initial.empty()) {
                    auto result = program.compute_device->upload(*field, package.fields[i].initial);
                    if (!result)
                        return fail(error,
                            "initializing field '" + package.fields[i].name +
                                "': " + result.error());
                }
                const auto after = program.compute_device->statistics();
                compute_stats.allocations += after.allocations - before.allocations;
                compute_stats.pool_hits += after.pool_hits - before.pool_hits;
                compute_stats.barriers += after.barriers - before.barriers;
                compute_stats.fetch_barriers += after.fetch_barriers - before.fetch_barriers;
                compute_stats.framebuffer_barriers +=
                    after.framebuffer_barriers - before.framebuffer_barriers;
                compute_stats.update_barriers += after.update_barriers - before.update_barriers;
                compute_stats.image_barriers += after.image_barriers - before.image_barriers;
                compute_stats.upload_bytes += after.upload_bytes - before.upload_bytes;
                if (!field)
                    return fail(error,
                        "allocating field '" + package.fields[i].name + "': " + field.error());
                compute_stats.live_bytes += field->layout().storage_bytes;
                count_storage(stats, field->layout().storage_bytes);
                pair.sides[side] = std::move(*field);
            }
        }
        GLuint stand_in = 0;
        for (std::size_t i = 0; i < package.textures.size(); ++i) {
            const auto &desc = package.textures[i];
            if (!desc.image.empty() || desc.first_owner_extent ||
                !(used_textures & (std::uint32_t{1} << i))) {
                continue;
            }
            auto &pair = textures[i];
            if (deferred_textures & (std::uint32_t{1} << i)) {
                if (!stand_in) {
                    const auto format = pixel_format(desc.format);
                    texture_storage(stand_in, desc, Extent{1, 1});
                    if (!gl_ok(error, "allocating texture")) {
                        return false;
                    }
                    if (!stand_in) return fail(error, "cannot create texture");
                    if (!clear_texture(saved, stand_in, format, Extent{1, 1}, stats, error)) {
                        return false;
                    }
                    count_storage(stats, std::size_t{1} * format.bytes);
                }
                for (unsigned side = 0; side < (desc.ping_pong ? 2U : 1U); ++side)
                    pair.names[side] = stand_in;
                continue;
            }
            const auto format = pixel_format(desc.format);
            const auto size = pair.size;
            for (unsigned side = 0; side < (desc.ping_pong ? 2U : 1U); ++side) {
                auto &name = pair.names[side];
                if (!take_spare(program, desc, size, name)) texture_storage(name, desc, size);
                if (!gl_ok(error, "allocating texture")) {
                    return false;
                }
                count_storage(stats, std::size_t{size.width} * size.height * format.bytes);
                if (desc.lifetime == Lifetime::Persistent &&
                    !clear_texture(saved, name, format, size, stats, error)) {
                    return false;
                }
            }
        }
        for (std::size_t i = 0; i < package.buffers.size(); ++i) {
            if (!(used_buffers & (std::uint32_t{1} << i))) continue;
            const auto &desc = package.buffers[i];
            auto &pair = buffers[i];
            for (unsigned side = 0; side < (desc.ping_pong ? 2U : 1U); ++side) {
                auto &name = pair.names[side];
                glGenBuffers(1, &name);
                glBindBuffer(GL_ARRAY_BUFFER, name);
                const auto *initial =
                    desc.initial.size() == desc.bytes ? desc.initial.data() : nullptr;
                glBufferData(
                    GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(desc.bytes), initial, GL_DYNAMIC_COPY);
                if (!gl_ok(error, "allocating buffer")) {
                    return false;
                }
                count_storage(stats, desc.bytes);
                if (initial) {
                    stats.upload_bytes += desc.bytes;
                    continue;
                }
                if (!desc.initial.empty()) {
                    glBufferSubData(GL_ARRAY_BUFFER,
                        0,
                        static_cast<GLsizeiptr>(desc.initial.size()),
                        desc.initial.data());
                    stats.upload_bytes += desc.initial.size();
                }
                for (std::size_t at = desc.initial.size(); at < desc.bytes;) {
                    const auto bytes = std::min(zeros_value.size(), desc.bytes - at);
                    glBufferSubData(GL_ARRAY_BUFFER,
                        static_cast<GLintptr>(at),
                        static_cast<GLsizeiptr>(bytes),
                        zeros_value.data());
                    at += bytes;
                    stats.upload_bytes += bytes;
                }
                if (!gl_ok(error, "initializing buffer")) {
                    return false;
                }
            }
        }
        for (std::size_t i = 0; i < package.meshes.size(); ++i) {
            if (!(used_meshes & (std::uint32_t{1} << i))) continue;
            const auto &mesh = package.meshes[i];
            if (!mesh.index_stream) continue;
            const bool consumed = std::ranges::any_of(package.passes, [i](const Pass &pass) {
                return pass.phase == Phase::Render && pass.mesh == static_cast<int>(i);
            });
            const bool initialized =
                consumed && std::ranges::any_of(package.passes, [&](const Pass &pass) {
                    return pass.phase == Phase::Initialize && !pass.cpu.empty() &&
                           std::ranges::any_of(pass.outputs, [i](Ref ref) {
                               return ref.kind == ResourceKind::MeshIndices && ref.index == i;
                           });
                });
            index_stream_needs_tick |= consumed && !initialized;
            auto &name = vaos[i].index_stream;
            glGenBuffers(1, &name);
            if (name == 0) return fail(error, "cannot create mesh index stream");
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glBufferData(GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(mesh.index_stream->bytes()),
                nullptr,
                GL_DYNAMIC_DRAW);
            if (!gl_ok(error, "allocating mesh index stream")) return false;
            count_storage(stats, mesh.index_stream->bytes());
        }
        if (depth_count != 0) {
            const auto previousRenderbuffer = integer(GL_RENDERBUFFER_BINDING);
            const hyprimate::ScopeExit restoreRenderbuffer{
                [&]() noexcept { glBindRenderbuffer(GL_RENDERBUFFER, previousRenderbuffer); }};
            for (unsigned i = 0; i < depth_count; ++i) {
                auto &depth = depth_attachments[i];
                if (!depth.size.width) continue;
                glGenRenderbuffers(1, &depth.name);
                if (depth.name == 0) return fail(error, "cannot create depth renderbuffer");
                glBindRenderbuffer(GL_RENDERBUFFER, depth.name);
                glRenderbufferStorage(
                    GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, depth.size.width, depth.size.height);
                if (!gl_ok(error, "allocating depth renderbuffer")) return false;
                count_storage(stats, std::size_t{depth.size.width} * depth.size.height * 4);
            }
        }
        for (std::size_t i = 0; i < package.passes.size(); ++i) {
            auto &fbo = framebuffers[i];
            if (fbo.size.width == 0) {
                continue;
            }
            const auto &first = package.passes[i].outputs.front();
            if (first.kind == ResourceKind::Texture &&
                (deferred_textures & (std::uint32_t{1} << first.index)))
                continue;
            if (!prepare_framebuffer(fbo,
                    package.passes[i],
                    textures,
                    fbo.depth_index == MAX_PASSES ? 0 : depth_attachments[fbo.depth_index].name,
                    error))
                return false;
        }
        for (unsigned i = 0; i < package.meshes.size(); ++i) {
            if (!(used_meshes & (std::uint32_t{1} << i))) continue;
            glGenVertexArrays(1, &vaos[i].name);
            if (vaos[i].name == 0) {
                return fail(error, "cannot create shader mesh VAO");
            }
            configure_mesh(program, i, true);
        }
        if (std::ranges::any_of(package.passes, [](const Pass &pass) { return pass.mesh < 0; })) {
            glGenVertexArrays(1, &empty_vao);
            if (empty_vao == 0) {
                return fail(error, "cannot create shader fullscreen VAO");
            }
        }
        if (program.has_feedback) {
            glGenTransformFeedbacks(1, &feedback);
            if (feedback == 0) {
                return fail(error, "cannot create shader transform feedback object");
            }
        }
        return gl_ok(error, "preparing shader instance");
    }
    bool Instance::Impl::GpuResourceStore::allocate_deferred(
        const Program::Impl &program, Statistics &stats, std::string &error) {
        const auto &package = program.PACKAGE;
        GLuint stand_in = 0;
        const hyprimate::ScopeExit release{[&]() noexcept {
            // New names are all generated before any old one is freed, so a cached
            // framebuffer attachment can never match a recycled name.
            if (stand_in) glDeleteTextures(1, &stand_in);
        }};
        {
            PrepareState saved(program.color);
            for (auto mask = deferred_textures; mask; mask &= mask - 1) {
                const auto i = static_cast<std::size_t>(std::countr_zero(mask));
                const auto &desc = package.textures[i];
                auto &pair = textures[i];
                const auto format = pixel_format(desc.format);
                if (!stand_in) stand_in = pair.names[0];
                pair.names = {};
                for (unsigned side = 0; side < (desc.ping_pong ? 2U : 1U); ++side) {
                    auto &name = pair.names[side];
                    if (!take_spare(program, desc, pair.size, name))
                        texture_storage(name, desc, pair.size);
                    if (!gl_ok(error, "allocating deferred texture")) return false;
                    if (!name) return fail(error, "cannot create deferred texture");
                    if (!clear_texture(saved, name, format, pair.size, stats, error)) return false;
                    count_storage(
                        stats, std::size_t{pair.size.width} * pair.size.height * format.bytes);
                }
            }
            for (std::size_t i = 0; i < package.passes.size(); ++i) {
                const auto &pass = package.passes[i];
                if (pass.outputs.empty()) continue;
                const auto &first = pass.outputs.front();
                if (first.kind != ResourceKind::Texture ||
                    !(deferred_textures & (std::uint32_t{1} << first.index)))
                    continue;
                if (framebuffers[i].size.width == 0) continue;
                if (!prepare_framebuffer(framebuffers[i], pass, textures, 0, error)) return false;
            }
        }
        deferred_textures = 0;
        return gl_ok(error, "restoring caller state after deferred storage");
    }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    namespace {
        struct DiagnosticFramebufferState {
            GLint read = integer(GL_READ_FRAMEBUFFER_BINDING);
            GLint draw = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            GLint pack_buffer = integer(GL_PIXEL_PACK_BUFFER_BINDING);
            std::array<GLint, 4> pack{};
            bool scissor;
            const IndexedColor &color;
            std::array<GLuint, 2> fbos{};
            explicit DiagnosticFramebufferState(const IndexedColor &api)
                : scissor(api.scissor_test()), color(api) {
                constexpr std::array<GLenum, 4> names{
                    GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
                for (std::size_t i = 0; i < names.size(); ++i) {
                    pack[i] = integer(names[i]);
                    glPixelStorei(names[i], i == 0 ? 1 : 0);
                }
                glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                color.scissor_test(false);
                glGenFramebuffers(2, fbos.data());
            }
            ~DiagnosticFramebufferState() {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
                glDeleteFramebuffers(2, fbos.data());
                color.scissor_test(scissor);
                constexpr std::array<GLenum, 4> names{
                    GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
                for (std::size_t i = 0; i < names.size(); ++i) glPixelStorei(names[i], pack[i]);
                glBindBuffer(GL_PIXEL_PACK_BUFFER, pack_buffer);
            }
            bool attach(GLenum target, GLuint fbo, GLuint texture, std::string &error) {
                glBindFramebuffer(target, fbo);
                glFramebufferTexture2D(target, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                if (glCheckFramebufferStatus(target) != GL_FRAMEBUFFER_COMPLETE)
                    return fail(error, "unsupported diagnostic texture framebuffer");
                return gl_ok(error, "preparing diagnostic texture framebuffer");
            }
        };
    }  // namespace
    bool Instance::Impl::GpuResourceStore::diagnostic_copy_textures(
        const Program::Impl &program, const GpuResourceStore &source, std::string &error) {
        DiagnosticFramebufferState state(program.color);
        if (!state.fbos[0] || !state.fbos[1])
            return fail(error, "cannot create diagnostic framebuffers");
        const auto &descs = program.PACKAGE.textures;
        for (std::size_t i = 0; i < descs.size(); ++i) {
            if (!descs[i].image.empty()) continue;
            auto &dst = textures[i];
            const auto &src = source.textures[i];
            if (src.size != dst.size || !src.size.bounded() || src.read > 1 ||
                (!descs[i].ping_pong && src.read != 0))
                return fail(error, "incompatible diagnostic texture extent or parity");
            for (unsigned side = 0; side < (descs[i].ping_pong ? 2U : 1U); ++side) {
                if (!src.names[side] || !dst.names[side] || src.names[side] == dst.names[side])
                    return fail(error, "aliased diagnostic texture storage");
                if (!state.attach(GL_READ_FRAMEBUFFER, state.fbos[0], src.names[side], error) ||
                    !state.attach(GL_DRAW_FRAMEBUFFER, state.fbos[1], dst.names[side], error))
                    return false;
                glBlitFramebuffer(0,
                    0,
                    src.size.width,
                    src.size.height,
                    0,
                    0,
                    src.size.width,
                    src.size.height,
                    GL_COLOR_BUFFER_BIT,
                    GL_NEAREST);
                if (!gl_ok(error, "copying diagnostic texture")) return false;
            }
            dst.read = src.read;
        }
        return true;
    }
    bool Instance::Impl::GpuResourceStore::diagnostic_read_texture(const Program::Impl &program,
        unsigned index,
        DiagnosticTextureImage &image,
        std::string &error) const {
        const auto &desc = program.PACKAGE.textures[index];
        const auto &pair = textures[index];
        if (!desc.image.empty() || !pair.size.bounded() || !pair.names[0] || pair.read > 1)
            return fail(error, "unavailable diagnostic mutable texture");
        DiagnosticFramebufferState state(program.color);
        if (!state.fbos[0]) return fail(error, "cannot create diagnostic framebuffer");
        DiagnosticTextureImage result;
        result.name = desc.name;
        result.width = pair.size.width;
        result.height = pair.size.height;
        result.read_side = pair.read;
        switch (desc.format) {
            case Format::R8:
            case Format::R16F:
            case Format::R32F:
                result.components = 1;
                break;
            case Format::RG8:
            case Format::RG16F:
            case Format::RG32F:
                result.components = 2;
                break;
            default:
                result.components = 4;
                break;
        }
        const bool normalized =
            desc.format == Format::R8 || desc.format == Format::RG8 || desc.format == Format::RGBA8;
        const auto count = std::size_t{result.width} * result.height;
        auto read = [&](unsigned side, std::vector<float> &pixels) {
            if (!pair.names[side] ||
                !state.attach(GL_READ_FRAMEBUFFER, state.fbos[0], pair.names[side], error))
                return false;
            pixels.resize(count * result.components);
            if (normalized) {
                std::vector<std::uint8_t> rgba(count * 4);
                glReadPixels(
                    0, 0, result.width, result.height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                if (!gl_ok(error, "reading diagnostic texture")) return false;
                for (std::size_t i = 0; i < count; ++i)
                    for (unsigned c = 0; c < result.components; ++c)
                        pixels[i * result.components + c] = rgba[i * 4 + c] / 255.F;
            } else {
                const auto layout =
                    static_cast<GLenum>(integer(GL_IMPLEMENTATION_COLOR_READ_FORMAT));
                const auto type = static_cast<GLenum>(integer(GL_IMPLEMENTATION_COLOR_READ_TYPE));
                const unsigned lanes = layout == GL_RED    ? 1U
                                       : layout == GL_RG   ? 2U
                                       : layout == GL_RGBA ? 4U
                                                           : 0U;
                const bool half_format = desc.format == Format::R16F ||
                                         desc.format == Format::RG16F ||
                                         desc.format == Format::RGBA16F;
                if (lanes < result.components ||
                    (type != GL_FLOAT && !(half_format && type == GL_HALF_FLOAT)))
                    return fail(error, "unsupported exact diagnostic float readback");
                if (type == GL_FLOAT) {
                    std::vector<float> values(count * lanes);
                    glReadPixels(0, 0, result.width, result.height, layout, type, values.data());
                    if (!gl_ok(error, "reading diagnostic texture")) return false;
                    for (std::size_t i = 0; i < count; ++i)
                        for (unsigned c = 0; c < result.components; ++c)
                            pixels[i * result.components + c] = values[i * lanes + c];
                } else {
                    std::vector<std::uint16_t> values(count * lanes);
                    glReadPixels(0, 0, result.width, result.height, layout, type, values.data());
                    if (!gl_ok(error, "reading diagnostic texture")) return false;
                    const auto to_float = [](std::uint16_t value) {
                        const std::uint32_t sign = std::uint32_t{value & 0x8000U} << 16;
                        const unsigned exponent = (value >> 10) & 31U;
                        const unsigned mantissa = value & 1023U;
                        if (!exponent) {
                            const float magnitude = std::ldexp(static_cast<float>(mantissa), -24);
                            return sign ? -magnitude : magnitude;
                        }
                        const std::uint32_t bits =
                            sign | (exponent == 31 ? 0x7f800000U : (exponent + 112U) << 23) |
                            (mantissa << 13);
                        return std::bit_cast<float>(bits);
                    };
                    for (std::size_t i = 0; i < count; ++i)
                        for (unsigned c = 0; c < result.components; ++c)
                            pixels[i * result.components + c] = to_float(values[i * lanes + c]);
                }
            }
            return true;
        };
        if (!read(pair.read, result.pixels) ||
            (desc.ping_pong && !read(pair.read ^ 1U, result.other_pixels)))
            return false;
        image = std::move(result);
        return true;
    }
#endif
}  // namespace hyprimate::shader

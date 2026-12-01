#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <nlohmann/json.hpp>

#include "GlHarness.hpp"
#include "../../../../examples/shaders/hyprimate_window_v1.h"
#include "shader/GlesRuntime.hpp"
#include "window/swarm/Swarm.hpp"
#include "window/swarm/SwarmGeometry.hpp"
#include "window/swarm/SwarmSprite.hpp"
#include "SwarmRasterParity.hpp"

namespace upload_probe {
    struct UploadedPrefix {
        GLuint buffer = 0;
        std::vector<std::byte> bytes;
    };

    bool capturing = false;
    std::vector<UploadedPrefix> prefixes;
    std::vector<GLsizei> field_instances;
}

extern "C" void GL_APIENTRY __real_glBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, const void *data);

extern "C" void GL_APIENTRY __wrap_glBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    if (upload_probe::capturing && target == GL_COPY_WRITE_BUFFER && size > 0) {
        GLint buffer = 0;
        glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &buffer);
        upload_probe::UploadedPrefix prefix{static_cast<GLuint>(buffer),
            std::vector<std::byte>(static_cast<std::size_t>(size))};
        std::memcpy(prefix.bytes.data(), data, prefix.bytes.size());
        upload_probe::prefixes.push_back(std::move(prefix));
    }
    __real_glBufferSubData(target, offset, size, data);
}

extern "C" void GL_APIENTRY __real_glDrawArraysInstanced(
    GLenum mode, GLint first, GLsizei count, GLsizei instances);
extern "C" void GL_APIENTRY __wrap_glDrawArraysInstanced(
    GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    if (upload_probe::capturing && mode == GL_TRIANGLE_STRIP && first == 0 && count == 4)
        upload_probe::field_instances.push_back(instances);
    __real_glDrawArraysInstanced(mode, first, count, instances);
}

namespace {
    namespace s = hyprimate::shader;
    using hyprimate::Box;
    using hyprimate::Edge;
    using hyprimate::EdgeSet;
    using hyprimate::SpriteFrame;
    using hyprimate::Swarm;
    using hyprimate::SwarmParams;
    using hyprimate::SwarmPlacement;
    using hyprimate::Transition;
    using upload_probe::UploadedPrefix;

    constexpr unsigned CANVAS_WIDTH = 440;
    constexpr unsigned CANVAS_HEIGHT = 300;
    constexpr std::uint64_t ACQUISITION_SEED = 0x123456789abcdef0ULL;
    constexpr std::uint64_t EVENT_SEED = 0x0fedcba987654321ULL;
    constexpr double FRAME_SECONDS = 1.0 / 64.0;
    constexpr double DURATION_SECONDS = 1.5;
    constexpr unsigned PUBLISHED_TICKS = 96;
    constexpr float PREFIX_TOLERANCE = 2.0e-4F;
    // A sub-millipixel bound allows native/WASM arithmetic to differ without
    // hiding a placement or padding regression in the device-space receipt.
    constexpr double BOUNDS_TOLERANCE = 2.0e-4;
    constexpr std::array<std::string_view, 6> PROJECT_OUTPUT_NAMES{
        "mask_vertices", "cut_vertices", "creature_vertices", "content_vertices",
        "piece_vertices", "body_vertices"};
    constexpr std::array<std::uint64_t, 3> OPEN_RASTER_TICKS{48, 84, 94};
    constexpr std::array<std::uint64_t, 5> MOVE_RASTER_TICKS{10, 40, 41, 80, 120};
    std::filesystem::path evidence_directory;
    nlohmann::json evidence = nlohmann::json::array();
    double evidence_scale = 1.0;

    void save_evidence(const std::vector<std::uint8_t> &native,
        const std::vector<std::uint8_t> &package, unsigned width, unsigned height,
        std::uint64_t tick, const char *scenario) {
        if (evidence_directory.empty()) return;
        const auto stem = std::to_string(evidence.size());
        const auto write_ppm = [&](const std::vector<std::uint8_t> &pixels, const std::string &name) {
            std::ofstream out(evidence_directory / name, std::ios::binary);
            if (!out) throw std::runtime_error("cannot create evidence image " + name);
            out << "P6\n" << width << " " << height << "\n255\n";
            for (unsigned y = height; y-- > 0;)
                for (unsigned x = 0; x < width; ++x) {
                    const auto offset = (static_cast<std::size_t>(y) * width + x) * 4;
                    out.write(reinterpret_cast<const char *>(pixels.data() + offset), 3);
                }
            if (!out) throw std::runtime_error("cannot write evidence image " + name);
        };
        const auto native_name = stem + "-native.ppm", package_name = stem + "-package.ppm";
        write_ppm(native, native_name);
        write_ppm(package, package_name);
        evidence.push_back({{"scenario", scenario}, {"tick", tick}, {"scale", evidence_scale},
            {"width", width}, {"height", height}, {"native", native_name}, {"package", package_name}});
        std::ofstream manifest(evidence_directory / "observations.json");
        manifest << evidence.dump(2) << '\n';
        if (!manifest) throw std::runtime_error("cannot write evidence observations");
    }

    using Vertex = swarm_replay_test::Vertex;
    using NativeRaster = swarm_replay_test::NativeRaster;
    using RasterMeshes = swarm_replay_test::Meshes;
    static_assert(sizeof(hyprimate::SwarmSurfaceBody) == 5 * sizeof(float));
    static_assert(DURATION_SECONDS == FRAME_SECONDS * PUBLISHED_TICKS);

    struct NativeAtlas {
        double core_share = 0.0;
        std::array<SpriteFrame, 8> frames{};
    };


    [[noreturn]] void fail(std::string message) {
        throw std::runtime_error(std::move(message));
    }

    void require(bool condition, std::string message) {
        if (!condition) fail(std::move(message));
    }


    class CaptureUploads {
      public:
        CaptureUploads() {
            require(!upload_probe::capturing, "nested GLES upload capture");
            upload_probe::prefixes.clear();
            upload_probe::field_instances.clear();
            upload_probe::capturing = true;
        }
        ~CaptureUploads() { upload_probe::capturing = false; }
        CaptureUploads(const CaptureUploads &) = delete;
        CaptureUploads &operator=(const CaptureUploads &) = delete;
    };

    NativeAtlas load_native_atlas(const std::string &path) {
        std::ifstream input(path);
        require(static_cast<bool>(input), "cannot open native atlas frame metadata: " + path);
        nlohmann::json json;
        try {
            input >> json;
        } catch (const std::exception &error) {
            fail("invalid native atlas frame metadata: " + std::string(error.what()));
        }
        require(json.is_object(), "native atlas frame metadata must be an object");
        require(json.contains("core_share") && json["core_share"].is_number(),
            "native atlas metadata is missing numeric core_share");
        require(json.contains("frames") && json["frames"].is_array() && json["frames"].size() == 8,
            "native atlas metadata must contain exactly eight measured frames");

        NativeAtlas atlas;
        atlas.core_share = json["core_share"].get<double>();
        require(std::isfinite(atlas.core_share) && atlas.core_share >= 0.0 && atlas.core_share <= 1.0,
            "native atlas core_share is not finite or outside [0, 1]");
        for (std::size_t i = 0; i < atlas.frames.size(); ++i) {
            const auto &entry = json["frames"][i];
            require(entry.is_object() && entry.contains("centre") && entry["centre"].is_array() &&
                    entry["centre"].size() == 2 && entry.contains("core") && entry["core"].is_number() &&
                    entry.contains("reach") && entry["reach"].is_number(),
                "native atlas frame " + std::to_string(i) + " has an invalid shape");
            auto &frame = atlas.frames[i];
            frame.centre = {entry["centre"][0].get<double>(), entry["centre"][1].get<double>()};
            frame.core = entry["core"].get<double>();
            frame.reach = entry["reach"].get<double>();
            require(std::isfinite(frame.centre.x) && std::isfinite(frame.centre.y) &&
                    std::isfinite(frame.core) && frame.core >= 0.0 &&
                    std::isfinite(frame.reach) && frame.reach >= 0.0,
                "native atlas frame " + std::to_string(i) + " contains invalid measurements");
        }
        return atlas;
    }

    std::size_t parameter_index(const s::Package &package, std::string_view name) {
        const auto found = std::ranges::find(package.parameters, name, &s::Parameter::name);
        require(found != package.parameters.end(), "Swarm package is missing parameter " + std::string(name));
        return static_cast<std::size_t>(found - package.parameters.begin());
    }

    double float_parameter(const s::Package &package, const s::Values &values, std::string_view name) {
        const auto index = parameter_index(package, name);
        require(index < values.size() && values[index].type == s::ValueType::Float,
            "Swarm package parameter " + std::string(name) + " is not a float");
        return values[index].numbers[0];
    }

    int int_parameter(const s::Package &package, const s::Values &values, std::string_view name) {
        const auto index = parameter_index(package, name);
        require(index < values.size() && values[index].type == s::ValueType::Int,
            "Swarm package parameter " + std::string(name) + " is not an integer");
        return values[index].integer;
    }

    bool close(double actual, double expected, double tolerance = 1.0e-5) {
        return std::isfinite(actual) && std::isfinite(expected) && std::abs(actual - expected) <= tolerance;
    }

    SwarmParams matched_default_parameters(const s::Package &package, const s::Values &values) {
        SwarmParams defaults{};
        require(int_parameter(package, values, "count") == defaults.count &&
                int_parameter(package, values, "lone_window_sides") == 15,
            "Swarm package defaults do not match native agent count or all-edge lone-window policy");
        constexpr std::array<std::pair<std::string_view, double SwarmParams::*>, 8> fields{{
            {"speed", &SwarmParams::speed}, {"stagger", &SwarmParams::stagger},
            {"cohesion", &SwarmParams::cohesion}, {"separation", &SwarmParams::separation},
            {"responsiveness", &SwarmParams::responsiveness}, {"settling", &SwarmParams::settling},
            {"wander", &SwarmParams::wander}, {"variation", &SwarmParams::variation}}};
        for (const auto &[name, member] : fields) {
            const auto value = float_parameter(package, values, name);
            require(close(value, defaults.*member),
                "Swarm package default differs from native parameter " + std::string(name));
            // Both solvers need the same effective input, including the f32 bank's 0.6 rounding.
            defaults.*member = value;
        }
        return defaults;
    }

    void require_swarm_package(const s::Package &package) {
        require(package.window_lifecycle.has_value() && package.supports(s::Event::Open) &&
                package.supports(s::Event::Close) && package.supports(s::Event::Move),
            "staged effect does not support Open, Close, and Move window lifecycles");
        const auto project = package.window_lifecycle->project_pass();
        require(project < package.passes.size() && package.passes[project].outputs.size() ==
                PROJECT_OUTPUT_NAMES.size(), "Swarm project pass does not publish six mesh prefixes");
        const auto &outputs = package.passes[project].outputs;
        for (std::size_t slot = 0; slot < outputs.size(); ++slot) {
            const auto &ref = outputs[slot];
            require(ref.kind == s::ResourceKind::Buffer && ref.index < package.buffers.size() &&
                    package.buffers[ref.index].name == PROJECT_OUTPUT_NAMES[slot],
                "Swarm project output slot " + std::to_string(slot) + " is not " +
                    std::string(PROJECT_OUTPUT_NAMES[slot]));
        }
        constexpr unsigned cell = hyprimate::swarm_geometry::CELL_PX;
        const auto atlas = std::ranges::find(package.textures, std::string_view{"atlas"}, &s::Texture::name);
        require(atlas != package.textures.end() && atlas->image_width == 10 * cell &&
                atlas->image_height == cell && atlas->image.size() ==
                    static_cast<std::size_t>(10 * cell) * cell * 4,
            "staged package atlas is not the native eight-frame atlas with two shape cells");
    }

    void put_box(double (&wire)[4], const Box &box) {
        wire[0] = box.x;
        wire[1] = box.y;
        wire[2] = box.w;
        wire[3] = box.h;
    }

    double compare_box(const double (&actual)[4], const Box &expected,
        std::string_view what, std::uint64_t tick) {
        const std::array values{expected.x, expected.y, expected.w, expected.h};
        double worst = 0;
        for (std::size_t i = 0; i < values.size(); ++i) {
            const double difference = std::abs(actual[i] - values[i]);
            if (!std::isfinite(difference) || difference > BOUNDS_TOLERANCE)
                fail("tick " + std::to_string(tick) + " " + std::string(what) + " component " +
                    std::to_string(i) + ": package=" + std::to_string(actual[i]) +
                    " native=" + std::to_string(values[i]));
            worst = std::max(worst, difference);
        }
        return worst;
    }

    Box padded_native_bounds(const Swarm &native) {
        Box bounds = native.bounds();
        if (bounds.w > 0.0 && bounds.h > 0.0) {
            bounds.x -= 2.0;
            bounds.y -= 2.0;
            bounds.w += 4.0;
            bounds.h += 4.0;
        } else {
            // The guest keeps ownership of the first all-invisible published frame with an empty draw.
            bounds = {0.0, 0.0, native.size().x, native.size().y};
        }
        return bounds;
    }

    template <typename T>
    void compare_prefix(const std::vector<T> &expected, const UploadedPrefix &uploaded,
        std::string_view name, std::uint64_t tick) {
        static_assert(sizeof(T) % sizeof(float) == 0);
        const std::size_t expected_bytes = expected.size() * sizeof(T);
        if (uploaded.bytes.size() != expected_bytes) {
            std::string detail;
            if (name == "mask_vertices") {
                const auto degenerate = [](const std::byte *data, std::size_t bytes) {
                    std::size_t count = 0;
                    constexpr std::size_t triangle_bytes = 12 * sizeof(float);
                    for (std::size_t offset = 0; offset + triangle_bytes <= bytes; offset += triangle_bytes) {
                        std::array<float, 12> v{};
                        std::memcpy(v.data(), data + offset, triangle_bytes);
                        const double area = (static_cast<double>(v[4]) - v[0]) * (v[9] - v[1]) -
                            (static_cast<double>(v[5]) - v[1]) * (v[8] - v[0]);
                        if (std::abs(area) <= 1.0e-12) ++count;
                    }
                    return count;
                };
                const auto *native = reinterpret_cast<const std::byte *>(expected.data());
                const auto *actual = uploaded.bytes.data();
                detail = " near_degenerate_triangles=" + std::to_string(degenerate(native, expected_bytes)) +
                    "/" + std::to_string(degenerate(actual, uploaded.bytes.size()));
                const auto common = std::min(expected_bytes, uploaded.bytes.size()) / sizeof(float);
                std::size_t lane = 0;
                for (; lane < common; ++lane) {
                    float a = 0, b = 0;
                    std::memcpy(&a, native + lane * sizeof(float), sizeof(float));
                    std::memcpy(&b, actual + lane * sizeof(float), sizeof(float));
                    if (!std::isfinite(a) || !std::isfinite(b) || std::abs(a - b) > PREFIX_TOLERANCE) break;
                }
                detail += " first_divergent_float=" + std::to_string(lane);
            }
            fail("tick " + std::to_string(tick) + " " + std::string(name) +
                " upload is not the actual staged prefix length: native=" +
                std::to_string(expected_bytes) + " uploaded=" + std::to_string(uploaded.bytes.size()) + detail);
        }
        const std::size_t float_count = expected_bytes / sizeof(float);
        for (std::size_t lane = 0; lane < float_count; ++lane) {
            float expected_value = 0.0F, actual_value = 0.0F;
            std::memcpy(&expected_value,
                reinterpret_cast<const std::byte *>(expected.data()) + lane * sizeof(float), sizeof(float));
            std::memcpy(&actual_value, uploaded.bytes.data() + lane * sizeof(float), sizeof(float));
            if (!std::isfinite(expected_value) || !std::isfinite(actual_value)) {
                fail("tick " + std::to_string(tick) + " " + std::string(name) +
                    " staged float lane " + std::to_string(lane) + " is nonfinite: native=" +
                    std::to_string(expected_value) + " uploaded=" + std::to_string(actual_value));
            }
            const double difference = std::abs(expected_value - actual_value);
            if (difference > PREFIX_TOLERANCE)
                fail("tick " + std::to_string(tick) + " " + std::string(name) +
                    " staged float lane " + std::to_string(lane) + " differs: native=" +
                    std::to_string(expected_value) + " uploaded=" + std::to_string(actual_value));
        }
    }

    void compare_mesh_uploads(const hyprimate::SwarmMeshes<Vertex> &meshes,
        std::array<GLuint, PROJECT_OUTPUT_NAMES.size()> &buffers, std::uint64_t tick) {
        std::size_t next = 0;
        const auto compare = [&](const auto &expected, std::size_t slot) {
            if (expected.empty()) return;
            require(next < upload_probe::prefixes.size(),
                "tick " + std::to_string(tick) + " omitted staged mesh upload " +
                    std::string(PROJECT_OUTPUT_NAMES[slot]));
            const auto &upload = upload_probe::prefixes[next++];
            require(upload.buffer != 0, "captured mesh prefix has no bound buffer object");
            if (buffers[slot] == 0) buffers[slot] = upload.buffer;
            require(buffers[slot] == upload.buffer,
                "tick " + std::to_string(tick) + " uploaded " + std::string(PROJECT_OUTPUT_NAMES[slot]) +
                    " to a different package buffer");
            compare_prefix(expected, upload, PROJECT_OUTPUT_NAMES[slot], tick);
        };
        compare(meshes.mask, 0);
        compare(meshes.walking_cut, 1);
        compare(meshes.creatures, 2);
        compare(meshes.content, 3);
        compare(meshes.pieces, 4);
        compare(meshes.bodies, 5);
        require(next == upload_probe::prefixes.size(),
            "tick " + std::to_string(tick) + " made an unaccounted window-buffer upload");
        const auto &draws = upload_probe::field_instances;
        require(meshes.bodies.size() <= 400 &&
                (meshes.bodies.empty() ? (draws.empty() || (draws.size() == 1 && draws[0] == 0)) :
                    (draws.size() == 1 && draws[0] == static_cast<GLsizei>(meshes.bodies.size()))),
            "tick " + std::to_string(tick) + " field draw instance count differs from projected bodies");
    }

    std::vector<std::uint8_t> read_rgba(GLuint framebuffer, unsigned width, unsigned height) {
        GLint previous_framebuffer = 0, previous_read_buffer = 0;
        GLint previous_pack_alignment = 4, previous_pack_buffer = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_framebuffer);
        glGetIntegerv(GL_READ_BUFFER, &previous_read_buffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &previous_pack_alignment);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous_pack_buffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
        glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
            GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        const GLenum error = glGetError();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous_framebuffer));
        glReadBuffer(static_cast<GLenum>(previous_read_buffer));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(previous_pack_buffer));
        glPixelStorei(GL_PACK_ALIGNMENT, previous_pack_alignment);
        require(error == GL_NO_ERROR, "cannot read Swarm package RGBA output");
        return pixels;
    }

    void compare_native_atlas(NativeRaster &native_raster, const s::Package &package) {
        const auto atlas = std::ranges::find(package.textures, std::string_view{"atlas"},
            &s::Texture::name);
        require(atlas != package.textures.end() &&
                atlas->image_width == native_raster.atlas_width() &&
                atlas->image_height == native_raster.atlas_height(),
            "staged Swarm atlas dimensions differ from the original native spider atlas");
        const auto native_pixels = native_raster.atlas_pixels();
        require(native_pixels.size() == atlas->image.size() &&
                std::equal(native_pixels.begin(), native_pixels.end(), atlas->image.begin()),
            "staged Swarm atlas pixels differ from the original native spider.png raster");
    }

    bool contains_sprite_art(const RasterMeshes &meshes) {
        const auto frame_uv = [](const Vertex &vertex) { return vertex.u < 0.82F; };
        return std::ranges::any_of(meshes.creatures, frame_uv) ||
            std::ranges::any_of(meshes.mask, frame_uv);
    }

    bool compare_raster_frame(NativeRaster &native_raster,
        const RasterMeshes &meshes,
        const s::Source &source,
        const s::Target &target,
        std::uint64_t tick,
        const char *scenario) {
        const auto native_pixels = native_raster.render(
            source.texture, source.width, source.height, meshes);
        const auto package_pixels = read_rgba(target.framebuffer, target.width, target.height);
        save_evidence(native_pixels, package_pixels, target.width, target.height, tick, scenario);
        swarm_replay_test::compare_rgba(native_pixels, package_pixels, tick, scenario, false);
        if (std::ranges::all_of(native_pixels, [](std::uint8_t channel) { return channel == 0; }))
            require(std::ranges::all_of(package_pixels, [](std::uint8_t channel) { return channel == 0; }),
                std::string(scenario) + " tick " + std::to_string(tick) +
                    " package raster is not empty when the native raster is empty");
        bool transparent = false, translucent = false, colored = false;
        for (std::size_t i = 0; i < native_pixels.size(); i += 4) {
            const auto alpha = native_pixels[i + 3];
            transparent |= alpha == 0;
            translucent |= alpha > 0 && alpha < 255;
            colored |= native_pixels[i] != 0 || native_pixels[i + 1] != 0 || native_pixels[i + 2] != 0;
        }
        return transparent && translucent && colored && contains_sprite_art(meshes);
    }

    class ReplayTargets {
      public:
        ReplayTargets(unsigned width = CANVAS_WIDTH, unsigned height = CANVAS_HEIGHT)
            : m_width(width), m_height(height) {
            glGenTextures(1, &m_source);
            glBindTexture(GL_TEXTURE_2D, m_source);
            configure_texture();
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const bool transparent =
                        (x < width / 4 && y < height / 5) ||
                        (x > 3 * width / 4 && y > 4 * height / 5);
                    const unsigned alpha = transparent ? 0U :
                        ((x + 3 * y) % 7 == 0 ? 255U : 64U + ((17 * x + 29 * y) % 191));
                    const unsigned red = 31U + ((13 * x + 7 * y) % 224);
                    const unsigned green = 19U + ((5 * x + 23 * y) % 232);
                    const unsigned blue = 37U + ((19 * x + 11 * y) % 218);
                    const std::size_t pixel = (static_cast<std::size_t>(y) * width + x) * 4;
                    pixels[pixel] = static_cast<std::uint8_t>((red * alpha + 127) / 255);
                    pixels[pixel + 1] = static_cast<std::uint8_t>((green * alpha + 127) / 255);
                    pixels[pixel + 2] = static_cast<std::uint8_t>((blue * alpha + 127) / 255);
                    pixels[pixel + 3] = static_cast<std::uint8_t>(alpha);
                }
            }
            const auto alpha_at = [&](unsigned x, unsigned y) {
                return pixels[(static_cast<std::size_t>(y) * width + x) * 4 + 3];
            };
            require(alpha_at(0, 0) == 0 && alpha_at(width - 1, 0) != 0 &&
                    alpha_at(0, height - 1) != 0 &&
                    alpha_at(width - 1, height - 1) == 0,
                "Swarm replay client fixture lost its asymmetric transparent corners");
            require(pixels[(static_cast<std::size_t>(height / 3) * width + width / 5) * 4] !=
                    pixels[(static_cast<std::size_t>(height / 3) * width + 4 * width / 5) * 4],
                "Swarm replay client fixture lost its asymmetric color pattern");
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
                GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

            glGenTextures(1, &m_output);
            glBindTexture(GL_TEXTURE_2D, m_output);
            configure_texture();
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            glGenFramebuffers(1, &m_framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_output, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "cannot create Swarm replay output framebuffer");
        }

        ~ReplayTargets() {
            if (m_framebuffer) glDeleteFramebuffers(1, &m_framebuffer);
            if (m_output) glDeleteTextures(1, &m_output);
            if (m_source) glDeleteTextures(1, &m_source);
        }

        ReplayTargets(const ReplayTargets &) = delete;
        ReplayTargets &operator=(const ReplayTargets &) = delete;

        s::Source source() const { return {m_source, m_width, m_height}; }
        s::Target target() const {
            return {.framebuffer = m_framebuffer, .texture = m_output,
                .width = m_width, .height = m_height, .clear_before_render = true};
        }

      private:
        static void configure_texture() {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }

        unsigned m_width, m_height;
        GLuint m_source = 0, m_output = 0, m_framebuffer = 0;
    };

    HyprimateWindowObservationV1 observation(std::uint64_t tick, double elapsed,
        const Box &goal, const Box &screen) {
        HyprimateWindowObservationV1 input{};
        input.tick = tick;
        input.acquisition_seed = ACQUISITION_SEED;
        input.event_seed = EVENT_SEED;
        input.event = HYPRIMATE_OPEN;
        input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        input.phase = HYPRIMATE_WINDOW_OBSERVE;
        input.flags = HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
        if (tick == 1) input.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
        input.delta_s = FRAME_SECONDS;
        input.event_elapsed_s = elapsed;
        input.requested_duration_s = DURATION_SECONDS;
        input.scale = 1.0;
        put_box(input.body, goal);
        put_box(input.capture, goal);
        put_box(input.goal_body, goal);
        put_box(input.rest_capture, goal);
        put_box(input.screen, screen);
        put_box(input.work_area, screen);
        return input;
    }

    void compare_body_action(const HyprimateWindowStepResultV1 &result,
        const Box &goal, bool entry, std::uint64_t tick) {
        if (entry) {
            require(result.action == HYPRIMATE_WINDOW_DRIVE,
                "tick " + std::to_string(tick) + " did not drive the first Open body to its goal");
            compare_box(result.body, goal, "entry body", tick);
        } else {
            require(result.action == HYPRIMATE_WINDOW_ACTION_NONE &&
                    std::ranges::all_of(result.body, [](double value) { return value == 0.0; }),
                "tick " + std::to_string(tick) + " unexpectedly changed the stationary window body");
        }
    }

    void replay_move(s::Program &program, const s::Values &values, const SwarmParams &native_params,
        const NativeAtlas &atlas, NativeRaster &native_raster,
        const s::Source &source, const s::Target &target, double scale, bool catchup = false);
    void replay_close(s::Program &program, std::size_t variation_index, const s::Values &values,
        const SwarmParams &native_params, const NativeAtlas &atlas, NativeRaster &native_raster,
        const s::Source &source, const s::Target &target, double scale);

    void run_replay(const std::string &effect_path, const std::string &metadata_path,
        bool require_es30) {
        gl_harness::CContext context(CANVAS_WIDTH, CANVAS_HEIGHT);
        if (!context.valid()) fail("SKIP: no GLES context");
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (require_es30 && (major != 3 || minor != 0)) fail("SKIP: test requires an actual GLES 3.0 context");
        std::fprintf(stderr, "%s | %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
        NativeRaster native_raster;

        const NativeAtlas atlas = load_native_atlas(metadata_path);
        auto loaded = s::load_package(effect_path);
        require(static_cast<bool>(loaded), loaded ? "" : loaded.error());
        auto defaults = s::parameter_values(*loaded);
        require(static_cast<bool>(defaults), defaults ? "" : defaults.error());
        const auto native_params = matched_default_parameters(*loaded, *defaults);
        const auto close_variation_index = parameter_index(*loaded, "variation");
        const auto count_index = parameter_index(*loaded, "count");
        require_swarm_package(*loaded);
        compare_native_atlas(native_raster, *loaded);

        s::Program program;
        std::string error;
        if (!program.initialize_window(std::move(*loaded), *defaults, error, eglGetProcAddress))
            fail("cannot prepare staged Swarm package: " + error);
        ReplayTargets targets;
        ReplayTargets grown_targets(520, 356);
        struct OpenFixture { double scale; int population; bool grown; };
        constexpr std::array fixtures{
            OpenFixture{1.0, 0, false}, OpenFixture{1.25, 0, false},
            OpenFixture{0.75, 0, false}, OpenFixture{1.5, 0, false},
            OpenFixture{1.0, 1, false}, OpenFixture{1.0, 17, false},
            OpenFixture{1.0, 400, false}, OpenFixture{1.0, 0, true}};
        for (const auto &[scale, population, grown] : fixtures) {
        const auto source = grown ? grown_targets.source() : targets.source();
        const auto target = grown ? grown_targets.target() : targets.target();
        evidence_scale = scale;
        auto fixture_values = *defaults;
        auto fixture_params = native_params;
        if (population) {
            fixture_values[count_index].integer = population;
            fixture_params.count = population;
        }
        std::size_t min_bodies = 400, max_bodies = 0, zero_body_frames = 0;
        s::Instance instance;
        require(instance.initialize(program, source.width, source.height, error),
            "cannot initialize staged Swarm instance: " + error);
        const Box goal{300.0 / scale, 210.0 / scale,
            source.width / scale, source.height / scale};
        constexpr Box screen{0.0, 0.0, 1280.0, 960.0};
        constexpr std::array all_edges{Edge::Top, Edge::Bottom, Edge::Left, Edge::Right};
        EdgeSet sides;
        for (const Edge edge : all_edges) sides.add(edge);

        Swarm native;
        native.begin(Transition::Open, fixture_params, EVENT_SEED,
            SwarmPlacement{.capture = goal, .body = goal, .screen = screen}, sides,
            DURATION_SECONDS * 1000.0);
        require(native.opening() && native.active(), "native Swarm rejected the fixed Open fixture");

        std::array<GLuint, PROJECT_OUTPUT_NAMES.size()> upload_buffers{};
        unsigned projected_ticks = 0;
        unsigned completed_tick = 0;
        double max_bounds_error = 0;
        bool saw_open_raster = false;
        const std::uint32_t edge_sides = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE |
            HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;

        for (std::uint64_t tick = 1; tick <= PUBLISHED_TICKS; ++tick) {
            const double elapsed = static_cast<double>(tick) * FRAME_SECONDS;
            auto wire = observation(tick, elapsed, goal, screen);
            wire.scale = scale;

            // This is one published observation, not one raw solver step. Swarm::advance owns the
            // internal 1/120-second accumulator; the package and native model receive the same delta.
            const bool native_active = native.advance(FRAME_SECONDS);
            HyprimateWindowStepResultV1 result{};
            require(instance.observe_window(wire, fixture_values, result, error, edge_sides),
                "observe tick " + std::to_string(tick) + ": " + error);
            const auto native_status = native_active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
            require(result.status == native_status,
                "published Draw/Complete status differs at tick " + std::to_string(tick));
            compare_body_action(result, goal, tick == 1 && native_active, tick);

            if (!native_active) {
                completed_tick = static_cast<unsigned>(tick);
                require(tick == PUBLISHED_TICKS && elapsed == DURATION_SECONDS &&
                        !native.active() && !native.closed(),
                    "native Open did not complete at the exact fixed duration");
                break;
            }

            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0.0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = ACQUISITION_SEED;
            frame.event = s::Event::Open;
            frame.elapsed = static_cast<float>(elapsed);
            frame.delta = static_cast<float>(FRAME_SECONDS);
            frame.duration = static_cast<float>(DURATION_SECONDS);
            frame.width = static_cast<float>(goal.w);
            frame.height = static_cast<float>(goal.h);
            frame.scale = static_cast<float>(scale);
            frame.geometry = {static_cast<float>(goal.x), static_cast<float>(goal.y),
                static_cast<float>(goal.w), static_cast<float>(goal.h)};
            frame.previous_geometry = frame.geometry;
            require(instance.project_window(wire, frame, error),
                "project tick " + std::to_string(tick) + ": " + error);

            const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->tick == tick,
                "projected Swarm pose does not belong to published tick " + std::to_string(tick));
            max_bounds_error = std::max(max_bounds_error,
                compare_box(staged->pose.bounds, padded_native_bounds(native), "padded native bounds", tick));

            hyprimate::SwarmMeshes<Vertex> meshes;
            const hyprimate::swarm_geometry::Box source_box{0.0, 0.0,
                static_cast<double>(source.width), static_cast<double>(source.height)};
            hyprimate::swarm_geometry::fill(native, atlas.frames, -0.5 * std::numbers::pi, 1.0,
                atlas.core_share, source_box, source_box, {0.0, 0.0},
                {static_cast<double>(source.width), static_cast<double>(source.height)}, meshes);

            upload_probe::prefixes.clear();
            {
                CaptureUploads capture;
                require(instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "owner render tick " + std::to_string(tick) + ": " + error);
            }
            compare_mesh_uploads(meshes, upload_buffers, tick);
            const auto drawn_bodies = upload_probe::field_instances.empty() ? 0U :
                static_cast<unsigned>(upload_probe::field_instances.front());
            min_bodies = std::min(min_bodies, static_cast<std::size_t>(drawn_bodies));
            max_bodies = std::max(max_bodies, static_cast<std::size_t>(drawn_bodies));
            zero_body_frames += drawn_bodies == 0;
            if (!population && std::ranges::find(OPEN_RASTER_TICKS, tick) != OPEN_RASTER_TICKS.end()) {
                saw_open_raster |= compare_raster_frame(native_raster, meshes, source, target, tick,
                    grown ? "resized fresh Open" : "Open");
            }
            ++projected_ticks;
            const auto committed_bytes = instance.statistics().upload_bytes;
            const auto committed = instance.window_pose(s::WindowPoseSelection::Committed);
            require(committed && committed->tick == tick,
                "owner upload did not commit tick " + std::to_string(tick));

            upload_probe::prefixes.clear();
            {
                CaptureUploads capture;
                require(instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "repeated owner render tick " + std::to_string(tick) + ": " + error);
            }
            require(upload_probe::prefixes.empty() && instance.statistics().upload_bytes == committed_bytes,
                "same-tick owner redraw uploaded already committed Swarm buffers");

            upload_probe::prefixes.clear();
            {
                CaptureUploads capture;
                require(instance.render_window(source, target, s::WindowDrawMode::Replay, tick, error),
                    "capture/replay render tick " + std::to_string(tick) + ": " + error);
            }
            require(upload_probe::prefixes.empty() && instance.statistics().upload_bytes == committed_bytes,
                "read-only capture/replay uploaded staged Swarm buffers");
        }
        require(completed_tick == PUBLISHED_TICKS && projected_ticks == PUBLISHED_TICKS - 1,
            "Swarm replay did not cover all Draw ticks and the exact terminal Complete tick");
        if (!population) require(saw_open_raster, "Open samples did not exercise mixed sprite raster");
        if (population) {
            require(max_bodies > 0 && max_bodies <= static_cast<std::size_t>(population) && zero_body_frames,
                "population fixture did not exercise both empty and active field draws");
            std::printf("population=%d field_instances_min=%zu field_instances_max=%zu zero_body_frames=%zu\n",
                population, min_bodies, max_bodies, zero_body_frames);
        }
        if (population == 400)
            replay_move(program, fixture_values, fixture_params, atlas, native_raster, source, target, scale, true);
        require(glGetError() == GL_NO_ERROR, "GLES error after Swarm package replay");
        if (!population && !grown) {
            replay_move(program, *defaults, native_params, atlas, native_raster, source, target, scale);
            replay_close(program, close_variation_index, *defaults, native_params, atlas, native_raster,
                source, target, scale);
        }
        std::printf("scale=%.2f size=%ux%u published_ticks=%u projected=%u complete_tick=%u duration=%.17g max_bounds_error=%.9g\n",
            scale, source.width, source.height, PUBLISHED_TICKS, projected_ticks, completed_tick, DURATION_SECONDS, max_bounds_error);
        }
    }
    HyprimateWindowObservationV1 move_observation(std::uint64_t tick, const Box &capture,
        const Box *from, bool held, const Box &screen) {
        HyprimateWindowObservationV1 input{};
        input.tick = tick;
        input.acquisition_seed = ACQUISITION_SEED;
        input.event_seed = EVENT_SEED;
        input.event = HYPRIMATE_MOVE;
        input.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        input.phase = HYPRIMATE_WINDOW_OBSERVE;
        input.flags = HYPRIMATE_WINDOW_MOVEMENT_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
        if (tick == 1) input.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
        if (held) input.flags |= HYPRIMATE_WINDOW_MOVE_HELD;
        input.delta_s = FRAME_SECONDS;
        input.event_elapsed_s = static_cast<double>(tick) * FRAME_SECONDS;
        input.requested_duration_s = DURATION_SECONDS;
        input.scale = 1.0;
        put_box(input.body, capture);
        put_box(input.capture, capture);
        put_box(input.goal_body, capture);
        put_box(input.rest_capture, capture);
        put_box(input.screen, screen);
        put_box(input.work_area, screen);
        if (from) {
            input.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
            put_box(input.motion_from_body, *from);
            put_box(input.motion_from_capture, *from);
            put_box(input.motion_body, capture);
            put_box(input.motion_capture, capture);
            input.sample_s = FRAME_SECONDS;
        }
        return input;
    }

    // The same held translation, release and natural regrouping on the native model and the
    // package, with one acquisition seed. Every published tick compares the Draw/Complete
    // status, the padded bounds, and all six mesh uploads against the shared geometry code.
    void replay_move(s::Program &program, const s::Values &values, const SwarmParams &native_params,
        const NativeAtlas &atlas, NativeRaster &native_raster,
        const s::Source &source, const s::Target &target, double scale, bool catchup) {
        s::Instance instance;
        std::string error;
        require(instance.initialize(program, CANVAS_WIDTH, CANVAS_HEIGHT, error),
            "cannot initialize staged Swarm Move instance: " + error);
        if (catchup) instance.profile_wasm(true);
        constexpr Box screen{0.0, 0.0, 1280.0, 960.0};
        const unsigned held_ticks = catchup ? 4 : 40;
        constexpr unsigned MAX_TICKS = 1200;
        Box capture{300.0 / scale, 210.0 / scale,
            CANVAS_WIDTH / scale, CANVAS_HEIGHT / scale};
        Swarm native;
        std::array<GLuint, PROJECT_OUTPUT_NAMES.size()> upload_buffers{};
        unsigned projected_ticks = 0, completed_tick = 0;
        double max_bounds_error = 0;
        bool saw_move_raster = false;
        double elapsed = 0.0;
        std::uint64_t max_math_calls = 0;

        for (std::uint64_t tick = 1; tick <= MAX_TICKS; ++tick) {
            const auto math_before = instance.wasm_statistics().math_calls;
            const bool held = tick <= held_ticks;
            const double delta = catchup ? (tick % 2 ? 0.125 : 0.25) : FRAME_SECONDS;
            elapsed += delta;
            const Box previous = capture;
            if (held) {
                capture.x = (std::round(capture.x * scale) + (tick % 3 == 0 ? 15.0 : 30.0)) / scale;
                capture.y = (std::round(capture.y * scale) + (tick % 4 == 0 ? -15.0 : 15.0)) / scale;
            }
            auto wire = move_observation(tick, capture, held ? &previous : nullptr, held, screen);
            wire.delta_s = delta;
            wire.event_elapsed_s = elapsed;
            if (held) wire.sample_s = delta;
            wire.scale = scale;
            if (tick == 1) {
                native.begin_movement(native_params, ACQUISITION_SEED,
                    SwarmPlacement{.capture = previous, .body = previous, .screen = screen});
                require(native.moving() && native.active(), "native Swarm rejected the Move fixture");
            }
            if (held) {
                native.update_movement(SwarmPlacement{.capture = capture, .body = capture, .screen = screen});
            }
            native.set_movement_params(native_params);
            const bool native_active = native.advance(delta, held);

            HyprimateWindowStepResultV1 result{};
            if (!instance.observe_window(wire, values, result, error))
                fail("observe Move tick " + std::to_string(tick) + " math_calls=" +
                    std::to_string(instance.wasm_statistics().math_calls - math_before) + ": " + error);
            const auto record_math = [&] {
                max_math_calls = std::max(max_math_calls, instance.wasm_statistics().math_calls - math_before);
            };
            require(result.status == (native_active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE),
                "Move Draw/Complete status differs at tick " + std::to_string(tick));
            require(result.action == HYPRIMATE_WINDOW_ACTION_NONE,
                "Move tick " + std::to_string(tick) + " unexpectedly drove or released the body");
            if (!native_active) {
                if (catchup) record_math();
                completed_tick = static_cast<unsigned>(tick);
                break;
            }

            wire.phase = HYPRIMATE_WINDOW_PROJECT;
            wire.delta_s = 0.0;
            s::Frame frame{};
            frame.tick = tick;
            frame.seed = ACQUISITION_SEED;
            frame.event = s::Event::Move;
            frame.elapsed = static_cast<float>(wire.event_elapsed_s);
            frame.delta = static_cast<float>(delta);
            frame.duration = static_cast<float>(DURATION_SECONDS);
            frame.width = static_cast<float>(capture.w);
            frame.height = static_cast<float>(capture.h);
            frame.scale = static_cast<float>(scale);
            frame.geometry = {static_cast<float>(capture.x), static_cast<float>(capture.y),
                static_cast<float>(capture.w), static_cast<float>(capture.h)};
            frame.previous_geometry = {static_cast<float>(previous.x), static_cast<float>(previous.y),
                static_cast<float>(previous.w), static_cast<float>(previous.h)};
            if (!instance.project_window(wire, frame, error))
                fail("project Move tick " + std::to_string(tick) + " math_calls=" +
                    std::to_string(instance.wasm_statistics().math_calls - math_before) + ": " + error);
            if (catchup) record_math();
            const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->tick == tick,
                "projected Swarm Move pose does not belong to tick " + std::to_string(tick));
            max_bounds_error = std::max(max_bounds_error,
                compare_box(staged->pose.bounds, padded_native_bounds(native), "padded native Move bounds", tick));

            hyprimate::SwarmMeshes<Vertex> meshes;
            const hyprimate::swarm_geometry::Box source_box{0.0, 0.0,
                static_cast<double>(CANVAS_WIDTH), static_cast<double>(CANVAS_HEIGHT)};
            hyprimate::swarm_geometry::fill(native, atlas.frames, -0.5 * std::numbers::pi, 1.0,
                atlas.core_share, source_box, source_box, {0.0, 0.0},
                {static_cast<double>(CANVAS_WIDTH), static_cast<double>(CANVAS_HEIGHT)}, meshes);
            upload_probe::prefixes.clear();
            {
                CaptureUploads capture_uploads;
                require(instance.render_window(source, target, s::WindowDrawMode::Owner, tick, error),
                    "owner render Move tick " + std::to_string(tick) + ": " + error);
            }
            compare_mesh_uploads(meshes, upload_buffers, tick);
            if ((!catchup && std::ranges::find(MOVE_RASTER_TICKS, tick) != MOVE_RASTER_TICKS.end()) ||
                (catchup && (tick == 3 || tick == 5))) {
                saw_move_raster |= compare_raster_frame(native_raster, meshes, source, target, tick, "translated Move");
            }
            ++projected_ticks;
        }
        require(completed_tick > held_ticks && projected_ticks + 1 == completed_tick,
            "native Swarm Move never regrouped, or the package did not complete with it");
        require(saw_move_raster, "Move samples did not exercise mixed sprite raster");
        require(glGetError() == GL_NO_ERROR, "GLES error after Swarm Move replay");
        std::printf("move_projected=%u move_complete_tick=%u held_ticks=%u catchup=%d max_math_calls=%llu move_max_bounds_error=%.9g\n",
            projected_ticks, completed_tick, held_ticks, catchup,
            static_cast<unsigned long long>(max_math_calls), max_bounds_error);
    }

    // Exercise a new Close and Close retained from each supported in-flight route.
    void replay_close(s::Program &program, std::size_t variation_index, const s::Values &values,
        const SwarmParams &native_params, const NativeAtlas &atlas, NativeRaster &native_raster,
        const s::Source &source, const s::Target &target, double scale) {
        constexpr Box screen{0.0, 0.0, 1280.0, 960.0};
        constexpr std::uint64_t close_seed = 0x27c8328a6cb31455ULL;
        constexpr std::uint32_t close_edges = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE |
            HYPRIMATE_WINDOW_EDGE_SIDES_TOP | HYPRIMATE_WINDOW_EDGE_SIDES_LEFT;
        constexpr std::uint32_t all_edges = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE |
            HYPRIMATE_WINDOW_EDGE_SIDES_ALONE;
        EdgeSet native_close_edges;
        native_close_edges.add(Edge::Top);
        native_close_edges.add(Edge::Left);
        EdgeSet native_all_edges;
        for (auto edge : {Edge::Top, Edge::Bottom, Edge::Left, Edge::Right}) native_all_edges.add(edge);
        auto close_values = values;
        close_values[variation_index].numbers[0] = 0.2F;
        auto close_params = native_params;
        close_params.variation = close_values[variation_index].numbers[0];
        ReplayTargets resized_targets(400, 270);
        ReplayTargets grown_targets(520, 356);

        {
            const Box goal{300.0 / scale, 210.0 / scale, CANVAS_WIDTH / scale, CANVAS_HEIGHT / scale};
            Box away = goal;
            away.x = 315.0 / scale;
            s::Instance instance;
            std::string error;
            require(instance.initialize(program, CANVAS_WIDTH, CANVAS_HEIGHT, error),
                "cannot initialize entry-motion recovery fixture: " + error);
            auto wire = observation(1, FRAME_SECONDS, goal, screen);
            wire.scale = scale;
            wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
            put_box(wire.motion_from_body, goal);
            put_box(wire.motion_from_capture, goal);
            put_box(wire.motion_body, away);
            put_box(wire.motion_capture, away);
            wire.sample_s = FRAME_SECONDS;
            HyprimateWindowStepResultV1 result{};
            require(instance.observe_window(wire, values, result, error, all_edges) &&
                    result.status == HYPRIMATE_WINDOW_DRAW,
                "cannot establish entry-motion recovery fixture: " + error);
            wire.tick = 2;
            wire.flags &= ~HYPRIMATE_WINDOW_EVENT_ENTRY;
            put_box(wire.motion_from_body, away);
            put_box(wire.motion_from_capture, away);
            put_box(wire.motion_body, goal);
            put_box(wire.motion_capture, goal);
            require(instance.observe_window(wire, values, result, error, all_edges) &&
                    result.status == HYPRIMATE_WINDOW_DRAW,
                "cannot restore entry-motion solver placement: " + error);
            wire = observation(3, 0, goal, screen);
            wire.scale = scale;
            wire.event = HYPRIMATE_CLOSE;
            wire.previous_event = HYPRIMATE_OPEN;
            wire.flags = HYPRIMATE_WINDOW_DYING | HYPRIMATE_WINDOW_EVENT_ENTRY |
                HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            wire.delta_s = 0;
            require(instance.observe_window(wire, close_values, result, error, close_edges) &&
                    result.status == HYPRIMATE_WINDOW_DRAW,
                "restored entry-motion placement did not retain Close: " + error);
        }

        if (scale == 1.25) {
            const Box aligned{300.0, 208.0, CANVAS_WIDTH / scale, CANVAS_HEIGHT / scale};
            for (unsigned event : {HYPRIMATE_OPEN, HYPRIMATE_MOVE, HYPRIMATE_CLOSE}) {
                for (unsigned component = 0; component != 4; ++component) {
                    s::Instance instance;
                    std::string error;
                    require(instance.initialize(program, CANVAS_WIDTH, CANVAS_HEIGHT, error),
                        "cannot initialize scaled geometry denial fixture: " + error);
                    auto wire = event == HYPRIMATE_MOVE
                        ? move_observation(1, aligned, &aligned, true, screen)
                        : observation(1, 0, aligned, screen);
                    wire.scale = scale;
                    wire.event = event;
                    if (event == HYPRIMATE_CLOSE)
                        wire.flags = HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_DYING;
                    double *capture = event == HYPRIMATE_OPEN ? wire.rest_capture : wire.capture;
                    capture[component] += 0.4;
                    HyprimateWindowStepResultV1 result{};
                    const bool accepted = instance.observe_window(wire, values, result, error,
                        event == HYPRIMATE_MOVE ? 0 : all_edges);
                    require(!accepted && error.find("status -15") != std::string::npos,
                        "nonaligned scaled capture was not denied for event " + std::to_string(event) +
                            " component " + std::to_string(component) + ": " + error);
                }
            }
            for (bool retained : {false, true}) {
                s::Instance instance;
                std::string error;
                require(instance.initialize(program, CANVAS_WIDTH, CANVAS_HEIGHT, error),
                    "cannot initialize mixed-scale denial fixture: " + error);
                auto wire = observation(1, FRAME_SECONDS, aligned, screen);
                wire.scale = scale;
                HyprimateWindowStepResultV1 result{};
                require(instance.observe_window(wire, values, result, error, all_edges) &&
                        result.status == HYPRIMATE_WINDOW_DRAW,
                    "cannot establish mixed-scale Open fixture: " + error);
                wire.tick = 2;
                wire.scale = 1.0;
                wire.flags = HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
                if (retained) {
                    wire.event = HYPRIMATE_CLOSE;
                    wire.previous_event = HYPRIMATE_OPEN;
                    wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
                }
                const bool accepted = instance.observe_window(wire, values, result, error, all_edges);
                require(!accepted && error.find("status -15") != std::string::npos,
                    "mixed-scale lifecycle was not denied: " + error);
            }
        }
        struct CloseFixture { std::uint32_t previous; unsigned prelude; bool grown; };
        constexpr std::array cases{
            CloseFixture{HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT, 0, false},
            CloseFixture{HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT, 0, true},
            CloseFixture{HYPRIMATE_OPEN, 48, false},
            CloseFixture{HYPRIMATE_OPEN, 56, false},
            CloseFixture{HYPRIMATE_MOVE, 20, false},
            CloseFixture{HYPRIMATE_OPEN, 64, false}};
        for (const auto &[previous, prelude, grown] : cases) {
            if (grown && scale != 1.0) continue;
            if (scale == 1.0 && previous == HYPRIMATE_OPEN && prelude == 56) continue;
            const char *scenario = previous == HYPRIMATE_OPEN ? "Open-to-Close" :
                previous == HYPRIMATE_MOVE ? "Move-to-Close" : grown ? "resized fresh Close" : "fresh Close";
            s::Instance instance;
            std::string error;
            const bool starts_small = previous == HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT && !grown;
            require(instance.initialize(program, grown ? 520 : starts_small ? 400 : CANVAS_WIDTH,
                        grown ? 356 : starts_small ? 270 : CANVAS_HEIGHT, error),
                std::string("cannot initialize ") + scenario + ": " + error);
            Swarm native;
            Swarm rebuilt_control;
            bool distinguished_rebuild = false;
            Box capture{300.0 / scale, 210.0 / scale,
                CANVAS_WIDTH / scale, CANVAS_HEIGHT / scale};
            // Preserve the original long scaled fixture's seeded trajectory.
            if (scale == 1.25 && previous == HYPRIMATE_OPEN && prelude == 64) {
                capture.x = 300.8;
                capture.y = 208.8;
            }
            if (starts_small) {
                capture.w = 400.0 / scale;
                capture.h = 270.0 / scale;
            }
            if (grown) {
                capture.w = 520.0 / scale;
                capture.h = 356.0 / scale;
            }
            std::array<GLuint, PROJECT_OUTPUT_NAMES.size()> buffers{};
            std::uint64_t tick = 0;
            bool saw_close_sprite = false;

            enum class RasterSample { None, Mixed, LateClose };
            const auto project = [&](HyprimateWindowObservationV1 wire, s::Event event,
                                     RasterSample material) {
                const double physical_width = capture.w * scale;
                const auto current_source = physical_width > 480 ? grown_targets.source() :
                    physical_width < 420 ? resized_targets.source() : source;
                const auto current_target = physical_width > 480 ? grown_targets.target() :
                    physical_width < 420 ? resized_targets.target() : target;
                wire.phase = HYPRIMATE_WINDOW_PROJECT;
                wire.delta_s = 0;
                s::Frame frame{};
                frame.tick = wire.tick;
                frame.seed = ACQUISITION_SEED;
                frame.event = event;
                frame.elapsed = static_cast<float>(wire.event_elapsed_s);
                frame.delta = static_cast<float>(FRAME_SECONDS);
                frame.duration = static_cast<float>(DURATION_SECONDS);
                frame.width = static_cast<float>(capture.w);
                frame.height = static_cast<float>(capture.h);
                frame.scale = static_cast<float>(scale);
                frame.geometry = {static_cast<float>(capture.x), static_cast<float>(capture.y),
                    static_cast<float>(capture.w), static_cast<float>(capture.h)};
                frame.previous_geometry = frame.geometry;
                require(instance.project_window(wire, frame, error),
                    std::string(scenario) + " project tick " + std::to_string(wire.tick) + ": " + error);
                const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
                require(staged && staged->tick == wire.tick && staged->pose.flags == 0 &&
                        staged->pose.progress == 0 &&
                        std::ranges::all_of(staged->pose.clip, [](double v) { return v == 0; }),
                    std::string(scenario) + " staged receipt is not exact");
                compare_box(staged->pose.bounds, padded_native_bounds(native), "Close replay bounds", wire.tick);
                const auto staged_bounds = std::to_array(staged->pose.bounds);
                hyprimate::SwarmMeshes<Vertex> meshes;
                const hyprimate::swarm_geometry::Box source_box{0, 0,
                    static_cast<double>(current_source.width), static_cast<double>(current_source.height)};
                hyprimate::swarm_geometry::fill(native, atlas.frames, -0.5 * std::numbers::pi, 1.0,
                    atlas.core_share, source_box, source_box, {0, 0},
                    {static_cast<double>(current_source.width), static_cast<double>(current_source.height)}, meshes);
                if (prelude == 48 && event == s::Event::Close && !distinguished_rebuild) {
                    hyprimate::SwarmMeshes<Vertex> rebuilt;
                    hyprimate::swarm_geometry::fill(rebuilt_control, atlas.frames, -0.5 * std::numbers::pi, 1.0,
                        atlas.core_share, source_box, source_box, {0, 0},
                        {static_cast<double>(current_source.width), static_cast<double>(current_source.height)}, rebuilt);
                    const auto differs = [](const auto &a, const auto &b) {
                        if (a.size() != b.size()) return true;
                        for (std::size_t i = 0; i < a.size() * sizeof(a[0]); i += sizeof(float)) {
                            float x, y;
                            std::memcpy(&x, reinterpret_cast<const std::byte *>(a.data()) + i, sizeof x);
                            std::memcpy(&y, reinterpret_cast<const std::byte *>(b.data()) + i, sizeof y);
                            if (std::abs(x - y) > PREFIX_TOLERANCE) return true;
                        }
                        return false;
                    };
                    distinguished_rebuild = differs(meshes.mask, rebuilt.mask) ||
                        differs(meshes.walking_cut, rebuilt.walking_cut) ||
                        differs(meshes.creatures, rebuilt.creatures) ||
                        differs(meshes.content, rebuilt.content) ||
                        differs(meshes.pieces, rebuilt.pieces) || differs(meshes.bodies, rebuilt.bodies);
                }
                upload_probe::prefixes.clear();
                {
                    CaptureUploads uploads;
                    require(instance.render_window(current_source, current_target, s::WindowDrawMode::Owner, wire.tick, error),
                        std::string(scenario) + " owner render: " + error);
                }
                compare_mesh_uploads(meshes, buffers, wire.tick);
                if (material != RasterSample::None) {
                    const bool mixed_sprite = compare_raster_frame(
                        native_raster, meshes, current_source, current_target, wire.tick, scenario);
                    if (event == s::Event::Close && material == RasterSample::Mixed)
                        saw_close_sprite |= mixed_sprite;
                }
                const auto *committed = instance.window_pose(s::WindowPoseSelection::Committed);
                require(committed && committed->tick == wire.tick && committed->pose.flags == 0 &&
                        committed->pose.progress == 0 &&
                        std::ranges::all_of(committed->pose.clip, [](double v) { return v == 0; }),
                    std::string(scenario) + " owner did not commit the exact receipt");
                require(std::ranges::equal(committed->pose.bounds, staged_bounds),
                    std::string(scenario) + " owner committed different bounds from the staged receipt");
                const auto bytes = instance.statistics().upload_bytes;
                upload_probe::prefixes.clear();
                {
                    CaptureUploads uploads;
                    require(instance.render_window(current_source, current_target, s::WindowDrawMode::Owner, wire.tick, error) &&
                            instance.render_window(current_source, current_target, s::WindowDrawMode::Replay, wire.tick, error),
                        std::string(scenario) + " repeated receipt render: " + error);
                }
                require(upload_probe::prefixes.empty() && instance.statistics().upload_bytes == bytes,
                    std::string(scenario) + " repeated receipt uploaded again");
            };

            // Cover both Open interruption phases, including the long scaled case.
            if (previous == HYPRIMATE_OPEN) {
                native.begin(Transition::Open, native_params, EVENT_SEED,
                    {.capture = capture, .body = capture, .screen = screen}, native_all_edges,
                    DURATION_SECONDS * 1000.0);
            }
            for (unsigned step = 1; step <= prelude; ++step) {
                ++tick;
                HyprimateWindowObservationV1 wire{};
                if (previous == HYPRIMATE_MOVE) {
                    const auto from = capture;
                    if (step != 15) {
                        capture.x = (std::round(capture.x * scale) + 15.0) / scale;
                        capture.y = (std::round(capture.y * scale) + 15.0) / scale;
                    }
                    if (step == 10 || step == 15) {
                        capture.w = (step == 10 ? 520.0 : 400.0) / scale;
                        capture.h = (step == 10 ? 356.0 : 270.0) / scale;
                    }
                    wire = move_observation(tick, capture, &from, true, screen);
                    if (step == 10 || step == 15)
                        wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_RESIZED |
                            (step == 10 ? HYPRIMATE_WINDOW_TRANSLATED : 0);
                    if (step == 1) native.begin_movement(native_params, ACQUISITION_SEED,
                        {.capture = from, .body = from, .screen = screen});
                    native.update_movement({.capture = capture, .body = capture, .screen = screen});
                    native.set_movement_params(native_params);
                } else {
                    const Box before_motion = capture;
                    if (prelude == 48 && (step == 6 || step == 10)) {
                        capture.x = (std::round(capture.x * scale) + 15.0) / scale;
                        capture.y = (std::round(capture.y * scale) + 15.0) / scale;
                        if (step == 10) {
                            capture.w = 520.0 / scale;
                            capture.h = 356.0 / scale;
                        }
                    }
                    wire = observation(tick, step * FRAME_SECONDS, capture, screen);
                    if (step <= 2) {
                        // Host motion can end at the driven goal on entry or after DRIVE.
                        // Native applies these samples, but their target placement is unchanged.
                        Box before = capture;
                        before.x = (std::round(capture.x * scale) - (step == 1 ? 30 : 15)) / scale;
                        const Box after = capture;
                        wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
                        put_box(wire.motion_from_body, before);
                        put_box(wire.motion_from_capture, before);
                        put_box(wire.motion_body, after);
                        put_box(wire.motion_capture, after);
                        wire.sample_s = FRAME_SECONDS;
                    }
                    if (prelude == 48 && (step == 6 || step == 10)) {
                        wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED |
                            (step == 10 ? HYPRIMATE_WINDOW_RESIZED : 0);
                        put_box(wire.motion_from_body, before_motion);
                        put_box(wire.motion_from_capture, before_motion);
                        put_box(wire.motion_body, capture);
                        put_box(wire.motion_capture, capture);
                        wire.sample_s = FRAME_SECONDS;
                    }
                    if (step == 2 || step == 3) {
                        // The host can recompute rest after DRIVE without a solver move.
                        wire.rest_capture[0] += 8 / scale;
                    }
                    if (wire.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE)
                        native.update_movement({.capture = capture, .body = capture, .screen = screen});
                }
                wire.scale = scale;
                require(native.advance(FRAME_SECONDS, previous == HYPRIMATE_MOVE),
                    std::string(scenario) + " prelude completed before interruption");
                HyprimateWindowStepResultV1 result{};
                require(instance.observe_window(wire, values, result, error,
                            previous == HYPRIMATE_OPEN ? all_edges : 0) &&
                        result.status == HYPRIMATE_WINDOW_DRAW,
                    std::string(scenario) + " prelude observe: " + error);
                if (previous == HYPRIMATE_OPEN) {
                    compare_body_action(result, capture, step == 1, tick);
                    // The host applies DRIVE and rereads the actual placement before project.
                    put_box(wire.body, capture);
                    put_box(wire.capture, capture);
                    if (step == 1) wire.rest_capture[0] += 8 / scale;
                }
                const auto sample = prelude == 48 && step == 10 ? RasterSample::LateClose :
                    previous == HYPRIMATE_MOVE && (step == 10 || step == 15) ? RasterSample::Mixed :
                    RasterSample::None;
                project(wire, previous == HYPRIMATE_OPEN ? s::Event::Open : s::Event::Move, sample);
            }

            native.begin(Transition::Close, close_params, close_seed,
                {.capture = capture, .body = capture, .screen = screen}, native_close_edges,
                DURATION_SECONDS * 1000.0);
            require(native.active(), std::string(scenario) + " native Close rejected");
            if (prelude == 48)
                rebuilt_control.begin(Transition::Close, close_params, close_seed,
                    {.capture = capture, .body = capture, .screen = screen}, native_close_edges,
                    DURATION_SECONDS * 1000.0);
            for (unsigned step = 0; step <= PUBLISHED_TICKS; ++step) {
                ++tick;
                auto wire = observation(tick, step * FRAME_SECONDS, capture, screen);
                wire.scale = scale;
                wire.event = HYPRIMATE_CLOSE;
                wire.previous_event = previous;
                wire.event_seed = close_seed;
                wire.flags = HYPRIMATE_WINDOW_DYING | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
                if (step == 0) {
                    wire.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
                    if (prelude) wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
                }
                wire.delta_s = step == 0 ? 0 : FRAME_SECONDS;
                const bool active = native.advance(wire.delta_s);
                if (prelude == 48) rebuilt_control.advance(wire.delta_s);
                HyprimateWindowStepResultV1 result{};
                require(instance.observe_window(wire, close_values, result, error, close_edges),
                    std::string(scenario) + " observe: " + error);
                require(result.status == (active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE) &&
                        result.action == HYPRIMATE_WINDOW_ACTION_NONE &&
                        std::ranges::all_of(result.body, [](double v) { return v == 0; }),
                    std::string(scenario) + " status or body receipt differs");
                if (step == 0 && prelude)
                    require(!instance.window_pose(s::WindowPoseSelection::Committed),
                        std::string(scenario) + " retained the old event's receipt");
                if (!active) {
                    require(step == PUBLISHED_TICKS && native.closed() &&
                            !instance.window_pose(s::WindowPoseSelection::Committed) &&
                            !instance.window_pose(s::WindowPoseSelection::Staged),
                        std::string(scenario) + " terminal Close or receipt is not exact");
                    break;
                }
                require(step < PUBLISHED_TICKS, std::string(scenario) + " missed terminal Close");
                const auto sample = step == 0 && prelude == 48 ? RasterSample::LateClose :
                    step == 0 || step == 24 || step == 48 ? RasterSample::Mixed :
                    step == 80 ? RasterSample::LateClose : RasterSample::None;
                project(wire, s::Event::Close, sample);
            }
            require(saw_close_sprite, std::string(scenario) + " material samples contained no sprite art");
            if (prelude == 48)
                require(distinguished_rebuild, "retained Open motion was indistinguishable from rebuilding Close");
        }
        // Each rejected observation gets its own instance because a guest error faults it.
        if (scale != 1.0) return;
        constexpr std::array rejection_cases{
            std::pair{0, -15}, std::pair{1, -15}, std::pair{3, -18}, std::pair{4, -12},
            std::pair{5, -12}, std::pair{6, -17}, std::pair{7, -10}, std::pair{8, -11},
            std::pair{9, -13}, std::pair{10, -14}, std::pair{11, -12}, std::pair{12, -12},
            std::pair{13, -12}, std::pair{14, -12}, std::pair{15, -12}};
        for (const auto &[invalid, status] : rejection_cases) {
            s::Instance instance;
            std::string error;
            require(instance.initialize(program, CANVAS_WIDTH, CANVAS_HEIGHT, error),
                "cannot initialize Close denial fixture: " + error);
            constexpr Box goal{300.0, 210.0, static_cast<double>(CANVAS_WIDTH), static_cast<double>(CANVAS_HEIGHT)};
            auto wire = observation(1, 0, goal, screen);
            wire.event = HYPRIMATE_CLOSE;
            wire.flags = HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_DYING;
            wire.delta_s = 0;
            auto sides = close_edges;
            if (invalid == 0) wire.capture[0] += 0.5;
            if (invalid == 1) { wire.scale = 1.25; wire.capture[0] += 0.4; }
            if (invalid == 3) sides = HYPRIMATE_WINDOW_EDGE_SIDES_AVAILABLE;
            if (invalid == 6) sides = 0;
            if (invalid == 7) wire.flags = HYPRIMATE_WINDOW_DYING;
            if (invalid == 8) wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            if (invalid == 4 || invalid == 9 || invalid == 10 || (invalid >= 12 && invalid <= 14)) {
                auto opening = observation(1, FRAME_SECONDS, goal, screen);
                if (invalid == 14) wire.capture[1] = std::nextafter(goal.y, goal.y + 1);
                HyprimateWindowStepResultV1 opening_result{};
                require(instance.observe_window(opening, values, opening_result, error, all_edges) &&
                        opening_result.status == HYPRIMATE_WINDOW_DRAW,
                    "cannot establish retained Open denial fixture: " + error);
                wire.tick = 2;
                wire.previous_event = HYPRIMATE_OPEN;
                wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
                if (invalid == 4) wire.capture[2] += 2;
                if (invalid == 9) wire.body[0] += 2;
                if (invalid == 10) wire.screen[0] += 2;
                if (invalid == 12) wire.capture[3] = std::nextafter(goal.h, goal.h + 1);
                if (invalid == 13) wire.capture[0] = std::nextafter(goal.x, goal.x + 1);
            }
            if (invalid == 5 || invalid == 11) {
                auto opening = observation(1, FRAME_SECONDS, goal, screen);
                HyprimateWindowStepResultV1 opening_result{};
                require(instance.observe_window(opening, values, opening_result, error, all_edges) &&
                        opening_result.status == HYPRIMATE_WINDOW_DRAW,
                    "cannot establish moving Open denial fixture: " + error);
                auto moved = observation(2, 2 * FRAME_SECONDS, goal, screen);
                Box away = goal;
                away.x += 10;
                moved.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE |
                    (invalid == 5 ? HYPRIMATE_WINDOW_TRANSLATED : HYPRIMATE_WINDOW_RESIZED);
                put_box(moved.motion_from_body, goal);
                put_box(moved.motion_from_capture, goal);
                put_box(moved.motion_body, away);
                put_box(moved.motion_capture, away);
                moved.sample_s = FRAME_SECONDS;
                require(instance.observe_window(moved, values, opening_result, error, all_edges) &&
                        opening_result.status == HYPRIMATE_WINDOW_DRAW,
                    "cannot observe moving Open denial fixture: " + error);
                wire.tick = 3;
                wire.previous_event = HYPRIMATE_OPEN;
                wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            }
            if (invalid == 15) {
                auto opening = observation(1, FRAME_SECONDS, goal, screen);
                Box away = goal;
                away.x += 10;
                opening.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE | HYPRIMATE_WINDOW_TRANSLATED;
                put_box(opening.motion_from_body, goal);
                put_box(opening.motion_from_capture, goal);
                put_box(opening.motion_body, away);
                put_box(opening.motion_capture, away);
                opening.sample_s = FRAME_SECONDS;
                HyprimateWindowStepResultV1 opening_result{};
                require(instance.observe_window(opening, values, opening_result, error, all_edges) &&
                        opening_result.status == HYPRIMATE_WINDOW_DRAW,
                    "cannot establish entry-motion Open denial fixture: " + error);
                wire.tick = 2;
                wire.previous_event = HYPRIMATE_OPEN;
                wire.flags |= HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            }
            HyprimateWindowStepResultV1 result{};
            require(!instance.observe_window(wire, close_values, result, error, sides),
                "incompatible Close fixture was accepted: " + std::to_string(invalid));
            require(error.find("status " + std::to_string(status)) != std::string::npos,
                "incorrect Close rejection status for fixture " + std::to_string(invalid) + ": " + error);
        }
    }

}  // namespace

int main(int argc, char **argv) try {
    bool require_es30 = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view option{argv[i]};
        if (option == "--require-es30" && !require_es30) require_es30 = true;
        else if (option == "--output" && evidence_directory.empty() && i + 1 < argc) {
            evidence_directory = argv[++i];
            std::filesystem::create_directories(evidence_directory);
        }
        else {
            std::fprintf(stderr, "unknown or repeated option: %s\n", argv[i]);
            return 2;
        }
    }
    if (argc < 3) {
        std::fprintf(stderr,
            "usage: %s <staged-effect.json> <atlas-frame-metadata.json> [--require-es30] [--output DIR]\n",
            argv[0]);
        return 2;
    }
    try {
        run_replay(argv[1], argv[2], require_es30);
    } catch (const std::runtime_error &error) {
        if (std::string_view(error.what()).starts_with("SKIP:")) {
            std::fprintf(stderr, "%s\n", error.what());
            return 77;
        }
        throw;
    }
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Swarm package replay: %s\n", error.what());
    return 1;
}

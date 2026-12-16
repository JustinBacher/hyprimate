#pragma once

// GLES 2.0 3D-texture atlas lowering (P3 Phase D3a): the host-side plan, R8
// volume repack and atlas upload that let a strict ES 2.0 context sample a
// sampler3D package texture, plus generation of the ESSL 1.00 helper that
// Phase B lowering injects in place of texture(sampler3D, vec3). Fail-closed:
// every path that cannot honour the contract returns a precise decline reason
// and touches no GL state. The GLES 3.x fast path never includes this header.
//
// The package runtime admits exactly one volume format (Format::R8, see
// src/shader/Package.cpp) and uploads single-level volumes only, so the atlas
// carries R8 bytes in a GL_LUMINANCE 2D texture and the helper has no LOD
// chain: mipmapped volumes are declined.

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    enum class Gles2VolumeWrap : std::uint8_t { Repeat, ClampToEdge, MirroredRepeat };
    enum class Gles2VolumeFilter : std::uint8_t { Nearest, Linear };

    struct Gles2VolumeDescriptor {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t depth = 0;
        Gles2VolumeFilter filter = Gles2VolumeFilter::Nearest;
        // Per-axis wrap, ordered x, y, z. The package manifest declares one
        // wrap key for all three axes; the runtime maps it onto this array.
        std::array<Gles2VolumeWrap, 3> wrap{
            {Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat, Gles2VolumeWrap::Repeat}};
        // No package ships mipmapped volumes; the helper has no LOD chain, so
        // such a descriptor is declined rather than approximated.
        bool mipmapped = false;
    };

    // Slice s of the volume lives in tile (s % tiles_per_row, s /
    // tiles_per_row) of the 2D atlas; tiles beyond the depth stay zero and
    // are never addressed by the helper.
    struct Gles2TextureAtlasLayout {
        std::uint32_t tiles_per_row = 0;
        std::uint32_t tiles_per_column = 0;
        std::uint32_t tiles = 0;
        std::uint32_t atlas_width = 0;
        std::uint32_t atlas_height = 0;
    };

    // Picks the tile layout for a W x H x D volume that fits GL_MAX_TEXTURE_SIZE
    // on both axes. Among fitting layouts it minimises max(atlas_width,
    // atlas_height), then the atlas area, then tiles_per_row, so the choice is
    // deterministic and keeps the atlas close to square. Declines mipmapped
    // volumes and volumes that cannot fit, with the reason.
    [[nodiscard]] std::expected<Gles2TextureAtlasLayout, std::string> plan_gles2_texture_atlas(
        const Gles2VolumeDescriptor &volume, std::uint32_t max_texture_size);

    // Repacks a tightly packed R8 volume — byte (z * height + y) * width + x,
    // the order src/shader/Package.cpp reads from volume assets and glTexSubImage3D
    // consumes — into atlas_width x atlas_height LUMINANCE bytes, row-major,
    // top row first. The atlas buffer is zeroed first, so tiles past the depth
    // are defined. Declines on a byte-length or layout mismatch.
    [[nodiscard]] std::expected<void, std::string> repack_gles2_volume_r8(
        std::span<const std::uint8_t> volume,
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t depth,
        const Gles2TextureAtlasLayout &layout,
        std::span<std::uint8_t> atlas);

    // Uploads the repacked atlas as a fresh GL_TEXTURE_2D (GL_LUMINANCE,
    // GL_UNSIGNED_BYTE, GL_NEAREST min/mag, GL_CLAMP_TO_EDGE wrap — every tap
    // the helper takes lands on a pixel centre, so no hardware filtering ever
    // crosses a tile border) on texture unit `unit`. The active texture unit,
    // the unit's previous GL_TEXTURE_2D binding and GL_UNPACK_ALIGNMENT are
    // restored before returning, including on the failure paths. Returns the
    // new texture name.
    [[nodiscard]] std::expected<GLuint, std::string> upload_gles2_texture_atlas(
        GLint unit, const Gles2TextureAtlasLayout &layout, std::span<const std::uint8_t> atlas);

    // The translator-side rewrite Phase B applies for texture(sampler3D, p):
    // the sampler keeps its GLSL name but is declared sampler2D bound to the
    // atlas, and every sample call is replaced by call(). The helper source is
    // a self-contained ESSL 1.00 function definition with the whole layout
    // (volume size, tile geometry, wrap modes, filter) baked in as constants,
    // so `uniforms` is empty — the only uniform is the sampler2D itself.
    struct Gles2VolumeSamplerRewrite {
        std::string sampler_name;
        std::string function_name;
        std::string source;
        std::vector<std::string> uniforms;

        [[nodiscard]] std::string call(std::string_view coordinate) const {
            std::string result;
            result.reserve(function_name.size() + sampler_name.size() + coordinate.size() + 4);
            result += function_name;
            result += '(';
            result += sampler_name;
            result += ", ";
            result += coordinate;
            result += ')';
            return result;
        }
    };

    // Generates the ESSL 1.00 helper for one volume sampler. The sampler name
    // is sanitised to a GLSL identifier (invalid characters become '_', an
    // empty result becomes "sampler", matching the Phase B convention) and
    // used for both the function name (hypr_volume3_<id>) and the sampler2D
    // uniform, which keeps the original name. The helper reproduces
    // texture(sampler3D, p) exactly: texel i is centred at (i + 0.5) / N,
    // nearest picks floor(c * N), linear interpolates from floor(c * N - 0.5)
    // (manual trilinear over the eight nearest-filtered atlas taps). Declines
    // descriptors the plan would reject and layouts inconsistent with the
    // descriptor.
    [[nodiscard]] std::expected<Gles2VolumeSamplerRewrite, std::string>
    generate_gles2_volume_sampler(const Gles2VolumeDescriptor &volume,
        const Gles2TextureAtlasLayout &layout,
        std::string_view sampler_name);
}  // namespace hyprimate::gl

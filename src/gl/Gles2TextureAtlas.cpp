#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "gl/Gles2TextureAtlas.hpp"

namespace hyprimate::gl {
    namespace {
        [[nodiscard]] std::string volume_identifier(std::string_view sampler_name) {
            std::string result;
            result.reserve(sampler_name.size());
            for (const char character : sampler_name) {
                if ((character >= 'a' && character <= 'z') ||
                    (character >= 'A' && character <= 'Z') ||
                    (character >= '0' && character <= '9') || character == '_') {
                    result.push_back(character);
                } else {
                    result.push_back('_');
                }
            }
            if (result.empty()) result = "sampler";
            return result;
        }

        [[nodiscard]] std::string float_literal(std::uint32_t value) {
            return std::to_string(value) + ".0";
        }

        [[nodiscard]] bool layout_matches(
            const Gles2VolumeDescriptor &volume, const Gles2TextureAtlasLayout &layout) {
            return layout.tiles_per_row != 0 && layout.tiles_per_column != 0 &&
                   layout.tiles == layout.tiles_per_row * layout.tiles_per_column &&
                   layout.tiles >= volume.depth &&
                   layout.atlas_width == layout.tiles_per_row * volume.width &&
                   layout.atlas_height == layout.tiles_per_column * volume.height;
        }

        // Per-axis ESSL 1.00 wrap of a coordinate onto [0, 1) (clamp and
        // mirrored repeat onto [0, 1], where the boundary value resolves to the
        // last texel). Mirrored repeat uses the closed triangle form, which
        // matches the GL_MIRRORED_REPEAT rule mod-2-then-reflect for every
        // input, including negatives.
        [[nodiscard]] std::string wrap_expression(
            std::string_view coordinate, Gles2VolumeWrap mode) {
            switch (mode) {
                case Gles2VolumeWrap::Repeat:
                    return "mod(" + std::string(coordinate) + ", 1.0)";
                case Gles2VolumeWrap::ClampToEdge:
                    return "clamp(" + std::string(coordinate) + ", 0.0, 1.0)";
                case Gles2VolumeWrap::MirroredRepeat:
                    return "1.0 - abs(mod(" + std::string(coordinate) + ", 2.0) - 1.0)";
            }
            return {};
        }

        // Emits, for one axis: the wrapped coordinate, the texel-space
        // coordinate, the floor-side index, the fractional weight and the next
        // index. GL samples texel i at the centre (i + 0.5) / N: nearest
        // filtering picks the texel whose centre is closest, i.e.
        // floor(c * N) on the pixel-corner grid; linear filtering interpolates
        // from t = floor(c * N - 0.5) with weight t - floor(t). For repeat the
        // indices wrap around; for clamp and mirrored repeat they saturate at
        // the edge texels (a coordinate of exactly 1.0 resolves onto the last
        // texel, one below the first texel centre onto the first).
        void emit_axis(std::string &source,
            std::string_view component,
            std::string_view view,
            std::uint32_t size,
            Gles2VolumeWrap mode,
            Gles2VolumeFilter filter,
            std::string_view index_name,
            std::string_view next_name,
            std::string_view weight_name) {
            const std::string index(index_name);
            const std::string raw = index + "r";
            const bool linear = filter == Gles2VolumeFilter::Linear;
            source += "    c.";
            source += component;
            source += " = ";
            source += wrap_expression(view, mode);
            source += ";\n";
            source += "    float " + index + "t = c." + std::string(component) + " * " +
                      float_literal(size);
            if (linear) source += " - 0.5";
            source += ";\n";
            source += "    float " + raw + " = floor(" + index + "t);\n";
            if (!linear) {
                // The wrapped coordinate is >= 0, so only the upper edge needs
                // saturating for nearest.
                source += "    " + raw + " = min(" + raw + ", " + float_literal(size - 1) + ");\n";
            }
            source +=
                "    float " + std::string(weight_name) + " = " + index + "t - " + raw + ";\n";
            source += "    float " + index + " = ";
            if (mode == Gles2VolumeWrap::Repeat) {
                source += linear ? "mod(" + raw + ", " + float_literal(size) + ")" : raw;
            } else {
                source += linear ? "max(" + raw + ", 0.0)" : raw;
            }
            source += ";\n";
            source += "    float " + std::string(next_name) + " = ";
            if (mode == Gles2VolumeWrap::Repeat) {
                source += "mod(" + raw + " + 1.0, " + float_literal(size) + ")";
            } else {
                source += "min(" + raw + " + 1.0, " + float_literal(size - 1) + ")";
            }
            source += ";\n";
        }

    }  // namespace

    std::expected<Gles2TextureAtlasLayout, std::string> plan_gles2_texture_atlas(
        const Gles2VolumeDescriptor &volume, std::uint32_t max_texture_size) {
        if (volume.mipmapped)
            return std::unexpected(
                "mipmapped 3D textures are not supported: the atlas helper has no LOD chain and "
                "the package runtime uploads single-level volumes");
        if (volume.width == 0 || volume.height == 0 || volume.depth == 0)
            return std::unexpected("volume dimensions must be non-zero");

        const std::uint64_t limit = max_texture_size;
        std::optional<Gles2TextureAtlasLayout> best;
        std::pair<std::uint64_t, std::uint64_t> best_score{{}, {}};
        const std::uint64_t max_tiles_per_row = volume.width == 0 ? 0 : limit / volume.width;
        for (std::uint64_t tiles_per_row = 1;
            tiles_per_row <= volume.depth && tiles_per_row <= max_tiles_per_row;
            ++tiles_per_row) {
            const std::uint64_t tiles_per_column =
                (volume.depth + tiles_per_row - 1) / tiles_per_row;
            const std::uint64_t atlas_width = tiles_per_row * volume.width;
            const std::uint64_t atlas_height = tiles_per_column * volume.height;
            if (atlas_height > limit) continue;
            const std::pair<std::uint64_t, std::uint64_t> score{
                std::max(atlas_width, atlas_height), atlas_width * atlas_height};
            if (best && score >= best_score) continue;
            best_score = score;
            best = Gles2TextureAtlasLayout{static_cast<std::uint32_t>(tiles_per_row),
                static_cast<std::uint32_t>(tiles_per_column),
                static_cast<std::uint32_t>(tiles_per_row * tiles_per_column),
                static_cast<std::uint32_t>(atlas_width),
                static_cast<std::uint32_t>(atlas_height)};
        }
        if (best) return *best;
        if (volume.width > max_texture_size)
            return std::unexpected("volume width " + std::to_string(volume.width) +
                                   " exceeds GL_MAX_TEXTURE_SIZE " +
                                   std::to_string(max_texture_size));
        return std::unexpected("volume " + std::to_string(volume.width) + "x" +
                               std::to_string(volume.height) + "x" + std::to_string(volume.depth) +
                               " cannot be tiled into an atlas within GL_MAX_TEXTURE_SIZE " +
                               std::to_string(max_texture_size));
    }

    std::expected<void, std::string> repack_gles2_volume_r8(std::span<const std::uint8_t> volume,
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t depth,
        const Gles2TextureAtlasLayout &layout,
        std::span<std::uint8_t> atlas) {
        const Gles2VolumeDescriptor volume_descriptor{width, height, depth};
        if (!layout_matches(volume_descriptor, layout))
            return std::unexpected("atlas layout is inconsistent with the volume dimensions");
        const std::uint64_t volume_bytes = static_cast<std::uint64_t>(width) * height * depth;
        if (volume.size() != volume_bytes)
            return std::unexpected("R8 volume byte length " + std::to_string(volume.size()) +
                                   " does not match " + std::to_string(width) + "x" +
                                   std::to_string(height) + "x" + std::to_string(depth) + " (" +
                                   std::to_string(volume_bytes) + " bytes)");
        const std::uint64_t atlas_bytes =
            static_cast<std::uint64_t>(layout.atlas_width) * layout.atlas_height;
        if (atlas.size() != atlas_bytes)
            return std::unexpected("atlas buffer holds " + std::to_string(atlas.size()) +
                                   " bytes, expected " + std::to_string(layout.atlas_width) + "x" +
                                   std::to_string(layout.atlas_height) + " (" +
                                   std::to_string(atlas_bytes) + " bytes)");

        std::fill(atlas.begin(), atlas.end(), std::uint8_t{0});
        for (std::uint32_t slice = 0; slice < depth; ++slice) {
            const std::uint32_t tile_row = slice / layout.tiles_per_row;
            const std::uint32_t tile_column = slice % layout.tiles_per_row;
            const std::uint64_t row_base =
                static_cast<std::uint64_t>(tile_row) * height * layout.atlas_width +
                static_cast<std::uint64_t>(tile_column) * width;
            const std::uint64_t volume_base = static_cast<std::uint64_t>(slice) * height * width;
            for (std::uint32_t row = 0; row < height; ++row) {
                std::memcpy(
                    atlas.data() + row_base + static_cast<std::uint64_t>(row) * layout.atlas_width,
                    volume.data() + volume_base + static_cast<std::uint64_t>(row) * width,
                    width);
            }
        }
        return {};
    }

    std::expected<GLuint, std::string> upload_gles2_texture_atlas(
        GLint unit, const Gles2TextureAtlasLayout &layout, std::span<const std::uint8_t> atlas) {
        if (layout.tiles_per_row == 0 || layout.tiles_per_column == 0 || layout.atlas_width == 0 ||
            layout.atlas_height == 0)
            return std::unexpected("atlas layout is degenerate");
        const std::uint64_t expected =
            static_cast<std::uint64_t>(layout.atlas_width) * layout.atlas_height;
        if (atlas.size() != expected)
            return std::unexpected("atlas buffer holds " + std::to_string(atlas.size()) +
                                   " bytes, expected " + std::to_string(expected));

        GLint saved_active = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &saved_active);
        GLint saved_alignment = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &saved_alignment);
        glActiveTexture(GL_TEXTURE0 + unit);
        GLint saved_binding = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved_binding);
        GLuint texture = 0;
        glGenTextures(1, &texture);
        if (texture == 0) {
            glBindTexture(GL_TEXTURE_2D, saved_binding);
            glPixelStorei(GL_UNPACK_ALIGNMENT, saved_alignment);
            glActiveTexture(saved_active);
            return std::unexpected("cannot create the atlas texture");
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_LUMINANCE,
            static_cast<GLsizei>(layout.atlas_width),
            static_cast<GLsizei>(layout.atlas_height),
            0,
            GL_LUMINANCE,
            GL_UNSIGNED_BYTE,
            atlas.data());
        glBindTexture(GL_TEXTURE_2D, saved_binding);
        glPixelStorei(GL_UNPACK_ALIGNMENT, saved_alignment);
        glActiveTexture(saved_active);
        return texture;
    }

    std::expected<Gles2VolumeSamplerRewrite, std::string> generate_gles2_volume_sampler(
        const Gles2VolumeDescriptor &volume,
        const Gles2TextureAtlasLayout &layout,
        std::string_view sampler_name) {
        if (volume.mipmapped)
            return std::unexpected(
                "mipmapped 3D textures are not supported: the atlas helper has no LOD chain");
        if (volume.width == 0 || volume.height == 0 || volume.depth == 0)
            return std::unexpected("volume dimensions must be non-zero");
        if (!layout_matches(volume, layout))
            return std::unexpected("atlas layout is inconsistent with the volume descriptor");

        const std::string identifier = volume_identifier(sampler_name);
        const std::string function_name = "hypr_volume3_" + identifier;
        const std::string tiles_per_row = float_literal(layout.tiles_per_row);
        const std::string atlas_width = float_literal(layout.atlas_width);
        const std::string atlas_height = float_literal(layout.atlas_height);

        std::string source;
        source += "// Generated 3D-volume atlas sampler: " + std::to_string(volume.width) + "x" +
                  std::to_string(volume.height) + "x" + std::to_string(volume.depth) + ", " +
                  (volume.filter == Gles2VolumeFilter::Nearest ? "nearest" : "linear") +
                  " filter, " + std::to_string(layout.tiles_per_row) + " tiles per row, " +
                  std::to_string(layout.atlas_width) + "x" + std::to_string(layout.atlas_height) +
                  " atlas. All layout constants are baked in; the only uniform is the sampler2D.\n";
        source += "float " + function_name + "(sampler2D atlas, vec3 coord) {\n";
        source += "    vec3 c = coord;\n";
        emit_axis(
            source, "x", "coord.x", volume.width, volume.wrap[0], volume.filter, "xi", "xn", "xf");
        emit_axis(
            source, "y", "coord.y", volume.height, volume.wrap[1], volume.filter, "yi", "yn", "yf");
        emit_axis(
            source, "z", "coord.z", volume.depth, volume.wrap[2], volume.filter, "zi", "zn", "zf");

        // Tile origins for the floor-side and next slice indices.
        source += "    float tr0 = floor(zi / " + tiles_per_row + ");\n";
        source += "    float tc0 = zi - tr0 * " + tiles_per_row + ";\n";
        source += "    float tr1 = floor(zn / " + tiles_per_row + ");\n";
        source += "    float tc1 = zn - tr1 * " + tiles_per_row + ";\n";

        // One tap per cube corner at the texel centre inside its tile; with
        // GL_NEAREST on the atlas and pixel-centre coordinates every tap reads
        // exactly one texel, so hardware filtering never crosses a tile border.
        const auto tap = [&](std::string_view column, std::string_view row, std::string_view tile) {
            std::string result = "    float v";
            result += column;
            result += row;
            result += tile;
            result += " = texture2D(atlas, vec2((tc";
            result += tile;
            result += " * " + std::to_string(volume.width) + ".0 + x";
            result += column;
            result += " + 0.5) / " + atlas_width + ", (tr";
            result += tile;
            result += " * " + std::to_string(volume.height) + ".0 + y";
            result += row;
            result += " + 0.5) / " + atlas_height + ")).x;\n";
            return result;
        };
        if (volume.filter == Gles2VolumeFilter::Nearest) {
            source += "    return texture2D(atlas, vec2((tc0 * " + std::to_string(volume.width) +
                      ".0 + xi + 0.5) / " + atlas_width + ", (tr0 * " +
                      std::to_string(volume.height) + ".0 + yi + 0.5) / " + atlas_height +
                      ")).x;\n";
        } else {
            source += tap("i", "i", "0");
            source += tap("n", "i", "0");
            source += tap("i", "n", "0");
            source += tap("n", "n", "0");
            source += tap("i", "i", "1");
            source += tap("n", "i", "1");
            source += tap("i", "n", "1");
            source += tap("n", "n", "1");
            source +=
                "    return mix(mix(mix(vii0, vni0, xf), mix(vin0, vnn0, xf), yf), "
                "mix(mix(vii1, vni1, xf), mix(vin1, vnn1, xf), yf), zf);\n";
        }
        source += "}\n";

        return Gles2VolumeSamplerRewrite{identifier, function_name, std::move(source), {}};
    }
}  // namespace hyprimate::gl

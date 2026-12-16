#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <new>
#include <string>

#include <fcntl.h>
#include <png.h>
#include <sys/stat.h>
#include <unistd.h>

#include "workspace/planet_hop/PlanetDepth.hpp"

namespace hyprimate::workspace::planet_hop {
    std::expected<DepthImage, std::string> read_depth_image(const std::string &path) {
        try {
            constexpr std::uintmax_t MAX_FILE = 16ULL * 1024ULL * 1024ULL;
            const int FD = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (FD < 0) {
                const int error = errno;
                return std::unexpected(
                    "cannot open depthSource: " + std::string(std::strerror(error)));
            }
            struct FileGuard {
                int fd;
                ~FileGuard() {
                    close(fd);
                }
            } file{FD};
            struct stat info{};
            if (fstat(FD, &info) != 0) {
                return std::unexpected("cannot inspect depthSource");
            }
            if (!S_ISREG(info.st_mode)) {
                return std::unexpected("depthSource must be a regular PNG file");
            }
            if (info.st_size <= 0) {
                return std::unexpected("depthSource is empty");
            }
            if (static_cast<std::uintmax_t>(info.st_size) > MAX_FILE) {
                return std::unexpected("depthSource exceeds the 16 MiB compressed input limit");
            }
            std::vector<char> bytes(static_cast<std::size_t>(info.st_size));
            std::size_t offset = 0;
            while (offset < bytes.size()) {
                const auto COUNT = read(FD, bytes.data() + offset, bytes.size() - offset);
                if (COUNT < 0 && errno == EINTR) {
                    continue;
                }
                if (COUNT <= 0) {
                    return std::unexpected("cannot read depthSource");
                }
                offset += static_cast<std::size_t>(COUNT);
            }
            png_image image{};
            image.version = PNG_IMAGE_VERSION;
            struct ImageGuard {
                png_image &image;
                ~ImageGuard() {
                    png_image_free(&image);
                }
            } guard{image};
            const auto decode_error = [&image]() {
                const std::string message = std::data(image.message);
                return message.empty() ? std::string("depthSource: invalid PNG image")
                                       : "depthSource: " + message;
            };
            if (png_image_begin_read_from_memory(&image, bytes.data(), bytes.size()) == 0) {
                return std::unexpected(decode_error());
            }
            if (image.width == 0 || image.height == 0 || image.width > 4096 ||
                image.height > 4096) {
                return std::unexpected("depthSource dimensions must be between 1 and 4096 pixels");
            }
            const std::size_t COUNT = static_cast<std::size_t>(image.width) * image.height;
            // For plain 8-bit grayscale without alpha or a palette, decode
            // directly into the result through the simplified API's gray format;
            // this keeps the gray sample (which is the red sample) without an
            // RGBA round trip. Every other format keeps the RGBA/red fallback.
            // png_image has no bit-depth member: capture the input format
            // before it is reassigned below. In that format
            // PNG_FORMAT_FLAG_LINEAR marks 16-bit samples, while COLOR, ALPHA
            // and COLORMAP mark color, alpha and palette images, all of which
            // keep the RGBA fallback. Those flags alone cannot separate 8-bit
            // from 1/2/4-bit grayscale, so also require the IHDR bit-depth
            // byte (offset 24: signature, chunk header, width, height) in the
            // bytes png_image_begin_read_from_memory has just validated to
            // be 8; sub-8-bit grayscale keeps the RGBA fallback as before.
            const png_uint_32 input_format = image.format;
            constexpr std::size_t IHDR_BIT_DEPTH_OFFSET = 24;
            constexpr std::size_t IHDR_COLOR_TYPE_OFFSET = 25;
            const bool plain_eight_bit_gray =
                (input_format & (PNG_FORMAT_FLAG_COLOR | PNG_FORMAT_FLAG_ALPHA |
                                    PNG_FORMAT_FLAG_COLORMAP | PNG_FORMAT_FLAG_LINEAR)) == 0 &&
                bytes.size() > IHDR_BIT_DEPTH_OFFSET &&
                static_cast<unsigned char>(bytes[IHDR_BIT_DEPTH_OFFSET]) == 8;
            if (plain_eight_bit_gray) {
                image.format = PNG_FORMAT_GRAY;
                DepthImage depth{.pixels = std::vector<unsigned char>(COUNT),
                    .width = image.width,
                    .height = image.height};
                if (png_image_finish_read(&image, nullptr, depth.pixels.data(), 0, nullptr) == 0) {
                    return std::unexpected(decode_error());
                }
                return depth;
            }
            // Opaque 8-bit RGB has no alpha sample: PNG_FORMAT_RGB runs the
            // same simplified-API transforms as the RGBA reference below
            // (file gamma/linearization and interlace assembly; the alpha
            // channel the reference synthesizes is constant opaque), so its
            // red bytes are identical while the transient decode buffer is
            // 3 bytes per pixel instead of 4. A tRNS chunk would make the
            // image non-opaque, so it disqualifies the fast path; every
            // other format keeps the exact RGBA fallback.
            const bool has_transparency_chunk = [&bytes]() {
                std::size_t offset = 8;
                while (offset + 12 <= bytes.size()) {
                    const std::size_t length =
                        (static_cast<std::size_t>(static_cast<unsigned char>(bytes[offset]))
                            << 24) |
                        (static_cast<std::size_t>(static_cast<unsigned char>(bytes[offset + 1]))
                            << 16) |
                        (static_cast<std::size_t>(static_cast<unsigned char>(bytes[offset + 2]))
                            << 8) |
                        static_cast<std::size_t>(static_cast<unsigned char>(bytes[offset + 3]));
                    if (std::memcmp(bytes.data() + offset + 4, "tRNS", 4) == 0) {
                        return true;
                    }
                    if (std::memcmp(bytes.data() + offset + 4, "IDAT", 4) == 0 ||
                        length > bytes.size()) {
                        return false;
                    }
                    offset += 12 + length;
                }
                return false;
            }();
            const bool opaque_eight_bit_rgb =
                (input_format & PNG_FORMAT_FLAG_COLOR) != 0 &&
                (input_format & (PNG_FORMAT_FLAG_ALPHA | PNG_FORMAT_FLAG_COLORMAP |
                                    PNG_FORMAT_FLAG_LINEAR)) == 0 &&
                bytes.size() > IHDR_COLOR_TYPE_OFFSET &&
                static_cast<unsigned char>(bytes[IHDR_BIT_DEPTH_OFFSET]) == 8 &&
                static_cast<unsigned char>(bytes[IHDR_COLOR_TYPE_OFFSET]) == PNG_COLOR_TYPE_RGB &&
                !has_transparency_chunk;
            if (opaque_eight_bit_rgb) {
                image.format = PNG_FORMAT_RGB;
                std::vector<unsigned char> rgb(COUNT * 3);
                if (png_image_finish_read(&image, nullptr, rgb.data(), 0, nullptr) == 0) {
                    return std::unexpected(decode_error());
                }
                DepthImage depth{.pixels = std::vector<unsigned char>(COUNT),
                    .width = image.width,
                    .height = image.height};
                for (std::size_t i = 0; i < COUNT; ++i) {
                    depth.pixels[i] = rgb[i * 3];
                }
                return depth;
            }
            // Decode through RGBA so the red channel is preserved exactly:
            // grayscale and palette inputs expand to RGBA with red equal to the
            // gray/palette red sample, while color inputs keep their red sample
            // instead of a luminance mix. Only the one-byte red samples are kept.
            image.format = PNG_FORMAT_RGBA;
            std::vector<unsigned char> rgba(COUNT * 4);
            if (png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr) == 0) {
                return std::unexpected(decode_error());
            }
            DepthImage depth{.pixels = std::vector<unsigned char>(COUNT),
                .width = image.width,
                .height = image.height};
            for (std::size_t i = 0; i < COUNT; ++i) {
                depth.pixels[i] = rgba[i * 4];
            }
            return depth;
        } catch (const std::bad_alloc &error) {
            return std::unexpected(
                std::string("cannot allocate depthSource image data: ") + error.what());
        }
    }
}  // namespace hyprimate::workspace::planet_hop

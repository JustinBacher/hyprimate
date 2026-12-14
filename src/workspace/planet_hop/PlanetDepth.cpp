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
            // Decode through RGBA so the red channel is preserved exactly:
            // grayscale and palette inputs expand to RGBA with red equal to the
            // gray/palette red sample, while color inputs keep their red sample
            // instead of a luminance mix. Only the one-byte red samples are kept.
            image.format = PNG_FORMAT_RGBA;
            const std::size_t COUNT = static_cast<std::size_t>(image.width) * image.height;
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

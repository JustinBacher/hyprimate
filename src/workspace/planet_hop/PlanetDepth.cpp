#include <cerrno>
#include <cstdint>
#include <iterator>

#include <fcntl.h>
#include <png.h>
#include <sys/stat.h>
#include <unistd.h>

#include "workspace/planet_hop/PlanetDepth.hpp"

namespace hyprimate::workspace::planet_hop {
    std::expected<DepthImage, std::string> read_depth_image(const std::string &path) {
        constexpr std::uintmax_t MAX_FILE = 16ULL * 1024ULL * 1024ULL;
        const int FD = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (FD < 0) {
            return std::unexpected("cannot open depthSource");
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
        if (png_image_begin_read_from_memory(&image, bytes.data(), bytes.size()) == 0) {
            return std::unexpected(std::data(image.message));
        }
        if (image.width == 0 || image.height == 0 || image.width > 4096 || image.height > 4096) {
            return std::unexpected("depthSource dimensions must be between 1 and 4096 pixels");
        }
        image.format = PNG_FORMAT_GRAY;
        DepthImage depth{.pixels = std::vector<unsigned char>(
                             static_cast<std::size_t>(image.width) * image.height),
            .width = image.width,
            .height = image.height};
        if (png_image_finish_read(&image, nullptr, depth.pixels.data(), 0, nullptr) == 0) {
            return std::unexpected(std::data(image.message));
        }
        return depth;
    }
}  // namespace hyprimate::workspace::planet_hop

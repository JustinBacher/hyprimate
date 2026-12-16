#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <png.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "Check.hpp"
#include "workspace/planet_hop/PlanetDepth.hpp"

namespace {
    std::string source_path;
    std::string fifo_path;
    bool hook_fired = false;
    bool open_called = false;
    bool swapped = false;

    void swap_once() {
        if (!hook_fired) {
            hook_fired = true;
            swapped = std::rename(fifo_path.c_str(), source_path.c_str()) == 0;
        }
    }

    using Pixels = std::vector<unsigned char>;

    bool write_png(const std::string &path,
        png_uint_32 width,
        png_uint_32 height,
        int color_type,
        int bit_depth,
        const std::vector<Pixels> &rows,
        const std::vector<png_color> &palette,
        bool interlaced,
        bool transparent_color = false) {
        FILE *file = std::fopen(path.c_str(), "wb");
        if (file == nullptr) {
            return false;
        }
        png_structp png_ptr =
            png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info_ptr = png_ptr != nullptr ? png_create_info_struct(png_ptr) : nullptr;
        struct PngGuard {
            png_structp png;
            png_infop info;
            FILE *file;
            ~PngGuard() {
                if (png != nullptr) {
                    png_destroy_write_struct(&png, &info);
                }
                std::fclose(file);
            }
        } guard{png_ptr, info_ptr, file};
        if (png_ptr == nullptr || info_ptr == nullptr) {
            return false;
        }
        if (setjmp(png_jmpbuf(png_ptr)) != 0) {
            return false;
        }
        png_init_io(png_ptr, file);
        png_set_IHDR(png_ptr,
            info_ptr,
            width,
            height,
            bit_depth,
            color_type,
            interlaced ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE,
            PNG_COMPRESSION_TYPE_DEFAULT,
            PNG_FILTER_TYPE_DEFAULT);
        if (!palette.empty()) {
            png_set_PLTE(png_ptr,
                info_ptr,
                const_cast<png_colorp>(palette.data()),
                static_cast<int>(palette.size()));
        }
        if (transparent_color) {
            png_color_16 transparent{};
            transparent.red = 10;
            transparent.green = 200;
            transparent.blue = 30;
            png_set_tRNS(png_ptr, info_ptr, nullptr, 0, &transparent);
        }
        png_write_info(png_ptr, info_ptr);
        std::vector<png_bytep> row_ptrs(height);
        for (png_uint_32 y = 0; y < height; ++y) {
            row_ptrs[y] = const_cast<unsigned char *>(rows[y].data());
        }
        png_write_image(png_ptr, row_ptrs.data());
        png_write_end(png_ptr, info_ptr);
        return true;
    }

    Pixels reference_red_pixels(const std::string &path) {
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        if (png_image_begin_read_from_file(&image, path.c_str()) == 0) {
            return {};
        }
        const std::size_t count = static_cast<std::size_t>(image.width) * image.height;
        image.format = PNG_FORMAT_RGBA;
        std::vector<unsigned char> rgba(count * 4);
        if (png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr) == 0) {
            png_image_free(&image);
            return {};
        }
        png_image_free(&image);
        Pixels result;
        result.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            result.push_back(rgba[i * 4]);
        }
        return result;
    }

    bool expect_depth(
        const std::string &path, unsigned width, unsigned height, const Pixels &expected) {
        const auto image = hyprimate::workspace::planet_hop::read_depth_image(path);
        return image.has_value() && image->width == width && image->height == height &&
               image->pixels == expected;
    }

    bool rejected(const std::string &path) {
        return !hyprimate::workspace::planet_hop::read_depth_image(path).has_value();
    }
}  // namespace

extern "C" int __real_open(const char *path, int flags, ...);
extern "C" int __wrap_open(const char *path, int flags, ...) {
    if (source_path == path) {
        open_called = true;
        swap_once();
    }
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        const auto mode = va_arg(args, int);
        va_end(args);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}

// The pre-fix ifstream implementation never calls the executable's open symbol.
// This legacy hook reproduces its race after file_size; the open hook above is
// required for the current descriptor-based implementation and future changes.
extern "C" std::uintmax_t real_file_size(const std::filesystem::path &, std::error_code &) noexcept
    asm("__real__ZNSt10filesystem9file_sizeERKNS_7__cxx114pathERSt10error_code");
extern "C" std::uintmax_t wrap_file_size(
    const std::filesystem::path &path, std::error_code &error) noexcept
    asm("__wrap__ZNSt10filesystem9file_sizeERKNS_7__cxx114pathERSt10error_code");
std::uintmax_t wrap_file_size(const std::filesystem::path &path, std::error_code &error) noexcept {
    const auto SIZE = real_file_size(path, error);
    if (!error && path == source_path) {
        swap_once();
    }
    return SIZE;
}

int main() {
    std::string directory =
        (std::filesystem::temp_directory_path() / "planet-depth-XXXXXX").string();
    CHECK(mkdtemp(directory.data()) != nullptr);
    if (g_failures != 0) {
        return 1;
    }
    source_path = directory + "/source.png";
    fifo_path = directory + "/replacement";
    {
        std::ofstream source(source_path);
        source << "nonempty";
        CHECK(source.good());
    }
    CHECK(mkfifo(fifo_path.c_str(), 0600) == 0);
    if (g_failures == 0) {
        // This executable is CPU-only: no EGL context or driver threads exist at fork.
        const pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            const auto prepared = hyprimate::workspace::planet_hop::read_depth_image(source_path);
            _exit(open_called && hook_fired && swapped && !prepared ? 0 : 1);
        }
        if (child > 0) {
            int status = 0;
            pid_t result = 0;
            for (int i = 0; i < 200 && result == 0; ++i) {
                do {
                    result = waitpid(child, &status, WNOHANG);
                } while (result < 0 && errno == EINTR);
                if (result == 0) {
                    usleep(10000);
                }
            }
            const bool finished = result == child;
            if (!finished) {
                kill(child, SIGKILL);
                do {
                    result = waitpid(child, &status, 0);
                } while (result < 0 && errno == EINTR);
            }
            CHECK(finished && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
    }

    const auto path_of = [&directory](const char *name) { return directory + "/" + name; };

    // Grayscale samples are the depth values, read directly.
    const std::string gray_path = path_of("gray.png");
    CHECK(write_png(gray_path,
        3,
        2,
        PNG_COLOR_TYPE_GRAY,
        8,
        std::vector<Pixels>{{3, 57, 76}, {133, 175, 244}},
        {},
        false));
    CHECK(expect_depth(gray_path, 3, 2, Pixels{3, 57, 76, 133, 175, 244}));

    // Color inputs keep their red sample, not a luminance mix.
    const std::string rgb_path = path_of("rgb.png");
    CHECK(write_png(rgb_path,
        2,
        2,
        PNG_COLOR_TYPE_RGB,
        8,
        std::vector<Pixels>{{10, 200, 30, 99, 0, 128}, {250, 1, 2, 7, 8, 9}},
        {},
        false));
    CHECK(expect_depth(rgb_path, 2, 2, Pixels{10, 99, 250, 7}));

    // Alpha is dropped without premultiplying the red sample.
    const std::string rgba_path = path_of("rgba.png");
    CHECK(write_png(rgba_path,
        2,
        1,
        PNG_COLOR_TYPE_RGBA,
        8,
        std::vector<Pixels>{{10, 200, 30, 255, 99, 0, 128, 40}},
        {},
        false));
    CHECK(expect_depth(rgba_path, 2, 1, Pixels{10, 99}));

    const std::string gray_alpha_path = path_of("gray-alpha.png");
    CHECK(write_png(gray_alpha_path,
        2,
        1,
        PNG_COLOR_TYPE_GRAY_ALPHA,
        8,
        std::vector<Pixels>{{10, 255, 99, 40}},
        {},
        false));
    CHECK(expect_depth(gray_alpha_path, 2, 1, Pixels{10, 99}));

    // Palette indices resolve to the palette red sample.
    const std::string palette_path = path_of("palette.png");
    CHECK(write_png(palette_path,
        2,
        1,
        PNG_COLOR_TYPE_PALETTE,
        8,
        std::vector<Pixels>{{0, 1}},
        std::vector<png_color>{png_color{10, 200, 30}, png_color{99, 0, 128}},
        false));
    CHECK(expect_depth(palette_path, 2, 1, Pixels{10, 99}));

    // Sub-8-bit grayscale expands to full-range samples.
    const std::string gray1_path = path_of("gray1.png");
    CHECK(write_png(
        gray1_path, 8, 1, PNG_COLOR_TYPE_GRAY, 1, std::vector<Pixels>{{0xB2}}, {}, false));
    CHECK(expect_depth(gray1_path, 8, 1, Pixels{255, 0, 255, 255, 0, 0, 255, 0}));

    // 16-bit samples reduce to their high byte.
    const std::string gray16_path = path_of("gray16.png");
    CHECK(write_png(gray16_path,
        2,
        1,
        PNG_COLOR_TYPE_GRAY,
        16,
        std::vector<Pixels>{{0x12, 0xFF, 0xAB, 0x34}},
        {},
        false));
    CHECK(expect_depth(gray16_path, 2, 1, reference_red_pixels(gray16_path)));

    const std::string rgb16_path = path_of("rgb16.png");
    CHECK(write_png(rgb16_path,
        2,
        1,
        PNG_COLOR_TYPE_RGB,
        16,
        std::vector<Pixels>{{0x12, 0xFF, 0, 0, 0, 0, 0xAB, 0x34, 0, 0, 0, 0}},
        {},
        false));
    CHECK(expect_depth(rgb16_path, 2, 1, reference_red_pixels(rgb16_path)));

    // Interlaced 8-bit RGB takes the opaque fast path only if its red
    // bytes match the RGBA reference in every interlace pass.
    const std::string rgb_interlaced_path = path_of("rgb-interlaced.png");
    std::vector<Pixels> rgb_interlaced_rows;
    Pixels rgb_interlaced_expected;
    for (unsigned y = 0; y < 4; ++y) {
        Pixels row;
        for (unsigned x = 0; x < 5; ++x) {
            const auto red = static_cast<unsigned char>(y * 10 + x);
            row.push_back(red);
            row.push_back(200);
            row.push_back(50);
            rgb_interlaced_expected.push_back(red);
        }
        rgb_interlaced_rows.push_back(row);
    }
    CHECK(
        write_png(rgb_interlaced_path, 5, 4, PNG_COLOR_TYPE_RGB, 8, rgb_interlaced_rows, {}, true));
    CHECK(expect_depth(rgb_interlaced_path, 5, 4, rgb_interlaced_expected));
    CHECK(expect_depth(rgb_interlaced_path, 5, 4, reference_red_pixels(rgb_interlaced_path)));

    const std::string rgb16_interlaced_path = path_of("rgb16-interlaced.png");
    CHECK(write_png(rgb16_interlaced_path,
        2,
        2,
        PNG_COLOR_TYPE_RGB,
        16,
        std::vector<Pixels>{{0x12, 0xFF, 0, 0, 0, 0, 0xAB, 0x34, 0, 0, 0, 0},
            {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}},
        {},
        true));
    CHECK(expect_depth(rgb16_interlaced_path, 2, 2, reference_red_pixels(rgb16_interlaced_path)));

    // tRNS makes RGB non-opaque: red keeps the RGBA reference value.
    const std::string rgb_transparent_path = path_of("rgb-trns.png");
    CHECK(write_png(rgb_transparent_path,
        2,
        1,
        PNG_COLOR_TYPE_RGB,
        8,
        std::vector<Pixels>{{10, 200, 30, 99, 0, 128}},
        {},
        false,
        true));
    CHECK(expect_depth(rgb_transparent_path, 2, 1, reference_red_pixels(rgb_transparent_path)));
    // Interlaced color: every pass lands in its final pixel position.
    std::vector<Pixels> interlaced_rows;
    Pixels interlaced_expected;
    for (unsigned y = 0; y < 4; ++y) {
        Pixels row;
        for (unsigned x = 0; x < 5; ++x) {
            const auto red = static_cast<unsigned char>(y * 10 + x);
            row.push_back(red);
            row.push_back(200);
            row.push_back(50);
            row.push_back(255);
            interlaced_expected.push_back(red);
        }
        interlaced_rows.push_back(row);
    }
    const std::string interlaced_path = path_of("interlaced-rgba.png");
    CHECK(write_png(interlaced_path, 5, 4, PNG_COLOR_TYPE_RGBA, 8, interlaced_rows, {}, true));
    CHECK(expect_depth(interlaced_path, 5, 4, interlaced_expected));

    // Interlaced grayscale accumulates in the output rows.
    std::vector<Pixels> interlaced_gray_rows;
    Pixels interlaced_gray_expected;
    for (unsigned y = 0; y < 3; ++y) {
        Pixels row;
        for (unsigned x = 0; x < 5; ++x) {
            const auto value = static_cast<unsigned char>(10 + y * 20 + x);
            row.push_back(value);
            interlaced_gray_expected.push_back(value);
        }
        interlaced_gray_rows.push_back(row);
    }
    const std::string interlaced_gray_path = path_of("interlaced-gray.png");
    CHECK(write_png(
        interlaced_gray_path, 5, 3, PNG_COLOR_TYPE_GRAY, 8, interlaced_gray_rows, {}, true));
    CHECK(expect_depth(interlaced_gray_path, 5, 3, interlaced_gray_expected));

    // Malformed and truncated inputs are rejected, never partially decoded.
    const std::string malformed_path = path_of("malformed.png");
    {
        std::ofstream malformed(malformed_path);
        malformed << "not a PNG";
        CHECK(malformed.good());
    }
    CHECK(rejected(malformed_path));

    const std::string truncated_path = path_of("truncated.png");
    {
        std::ifstream valid(gray_path, std::ios::binary);
        std::vector<char> bytes(
            (std::istreambuf_iterator<char>(valid)), std::istreambuf_iterator<char>());
        CHECK(bytes.size() > 16);
        bytes.resize(bytes.size() / 2);
        std::ofstream truncated(truncated_path, std::ios::binary);
        truncated.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        CHECK(truncated.good());
    }
    CHECK(rejected(truncated_path));

    std::filesystem::remove_all(directory);
    return g_failures == 0 ? 0 : 1;
}

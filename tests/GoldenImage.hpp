#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include <png.h>

namespace golden_image {

    struct Comparison {
        int max_delta = 0;
        double mean_delta = 0.0;
        std::size_t alpha_errors = 0;
        std::size_t outliers = 0;
        std::size_t pixels = 0;
    };

    struct Tolerance {
        int max_delta = 3;
        double mean_delta = 0.5;
        int outlier_threshold = 2;
        std::size_t max_outliers = 0;
        bool exact_alpha = false;
    };

    inline bool save_rgba_png(const std::filesystem::path &path,
        unsigned width,
        unsigned height,
        const std::uint8_t *rgba,
        std::string &error) {
        if (width == 0 || height == 0 || rgba == nullptr) {
            error = "invalid image dimensions or buffer";
            return false;
        }
        std::error_code ec;
        if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "failed to create directory for " + path.string() + ": " + ec.message();
            return false;
        }
        FILE *file = std::fopen(path.c_str(), "wb");
        if (file == nullptr) {
            error = "failed to open " + path.string() + " for writing";
            return false;
        }
        png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info = png != nullptr ? png_create_info_struct(png) : nullptr;
        if (png == nullptr || info == nullptr) {
            if (png != nullptr) png_destroy_write_struct(&png, info != nullptr ? &info : nullptr);
            std::fclose(file);
            error = "libpng write initialization failed";
            return false;
        }
        if (setjmp(png_jmpbuf(png)) != 0) {
            png_destroy_write_struct(&png, &info);
            std::fclose(file);
            error = "libpng write error for " + path.string();
            return false;
        }
        png_init_io(png, file);
        png_set_IHDR(png,
            info,
            width,
            height,
            8,
            PNG_COLOR_TYPE_RGBA,
            PNG_INTERLACE_NONE,
            PNG_COMPRESSION_TYPE_DEFAULT,
            PNG_FILTER_TYPE_DEFAULT);
        png_write_info(png, info);
        std::vector<png_const_bytep> rows(height);
        const std::size_t stride = static_cast<std::size_t>(width) * 4;
        for (unsigned y = 0; y < height; ++y) {
            rows[y] = rgba + static_cast<std::size_t>(height - 1 - y) * stride;
        }
        png_write_image(png, const_cast<png_bytepp>(rows.data()));
        png_write_end(png, nullptr);
        png_destroy_write_struct(&png, &info);
        std::fclose(file);
        return true;
    }

    inline bool load_rgba_png(const std::filesystem::path &path,
        unsigned &width,
        unsigned &height,
        std::vector<std::uint8_t> &rgba,
        std::string &error) {
        FILE *file = std::fopen(path.c_str(), "rb");
        if (file == nullptr) {
            error = "missing golden image " + path.string();
            return false;
        }
        png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info = png != nullptr ? png_create_info_struct(png) : nullptr;
        if (png == nullptr || info == nullptr) {
            if (png != nullptr)
                png_destroy_read_struct(&png, info != nullptr ? &info : nullptr, nullptr);
            std::fclose(file);
            error = "libpng read initialization failed";
            return false;
        }
        if (setjmp(png_jmpbuf(png)) != 0) {
            png_destroy_read_struct(&png, &info, nullptr);
            std::fclose(file);
            error = "libpng read error for " + path.string();
            return false;
        }
        png_init_io(png, file);
        png_read_info(png, info);
        width = png_get_image_width(png, info);
        height = png_get_image_height(png, info);
        const png_byte colorType = png_get_color_type(png, info);
        const png_byte bitDepth = png_get_bit_depth(png, info);
        if (colorType != PNG_COLOR_TYPE_RGBA || bitDepth != 8) {
            png_destroy_read_struct(&png, &info, nullptr);
            std::fclose(file);
            error = "golden image " + path.string() + " is not 8-bit RGBA";
            return false;
        }
        const std::size_t stride = static_cast<std::size_t>(width) * 4;
        rgba.resize(stride * height);
        std::vector<png_bytep> rows(height);
        for (unsigned y = 0; y < height; ++y) {
            rows[y] = rgba.data() + static_cast<std::size_t>(height - 1 - y) * stride;
        }
        png_read_image(png, rows.data());
        png_read_end(png, nullptr);
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(file);
        return true;
    }

    inline Comparison compare_rgba(const std::uint8_t *reference,
        const std::uint8_t *candidate,
        std::size_t pixel_count,
        int outlier_threshold) {
        Comparison result;
        result.pixels = pixel_count;
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < pixel_count; ++i) {
            const std::size_t base = i * 4;
            int pixelMax = 0;
            for (std::size_t c = 0; c < 4; ++c) {
                const int delta = std::abs(
                    static_cast<int>(reference[base + c]) - static_cast<int>(candidate[base + c]));
                result.max_delta = std::max(result.max_delta, delta);
                pixelMax = std::max(pixelMax, delta);
                total += static_cast<std::uint64_t>(delta);
                if (c == 3 && delta != 0) ++result.alpha_errors;
            }
            if (pixelMax > outlier_threshold) ++result.outliers;
        }
        result.mean_delta = pixel_count > 0
                                ? static_cast<double>(total) / static_cast<double>(pixel_count * 4)
                                : 0.0;
        return result;
    }

    inline bool verify_or_update(const std::filesystem::path &path,
        unsigned width,
        unsigned height,
        const std::uint8_t *candidate,
        const Tolerance &tolerance,
        bool update_golden,
        const char *label) {
        std::string error;
        if (update_golden) {
            if (!save_rgba_png(path, width, height, candidate, error)) {
                std::fprintf(stderr, "golden save %s: %s\n", label, error.c_str());
                return false;
            }
            std::printf("UPDATED golden %s -> %s (%ux%u)\n", label, path.c_str(), width, height);
            return true;
        }
        unsigned refWidth = 0;
        unsigned refHeight = 0;
        std::vector<std::uint8_t> reference;
        if (!load_rgba_png(path, refWidth, refHeight, reference, error)) {
            std::fprintf(stderr, "golden load %s: %s\n", label, error.c_str());
            return false;
        }
        if (refWidth != width || refHeight != height) {
            std::fprintf(stderr,
                "golden %s dimension mismatch: expected %ux%u, got %ux%u\n",
                label,
                refWidth,
                refHeight,
                width,
                height);
            return false;
        }
        const Comparison delta = compare_rgba(reference.data(),
            candidate,
            static_cast<std::size_t>(width) * height,
            tolerance.outlier_threshold);
        const bool ok = delta.max_delta <= tolerance.max_delta &&
                        delta.mean_delta <= tolerance.mean_delta &&
                        delta.outliers <= tolerance.max_outliers &&
                        (!tolerance.exact_alpha || delta.alpha_errors == 0);
        const char *verbose = std::getenv("HYPRIMATE_GOLDEN_VERBOSE");
        if (!ok || (verbose != nullptr && verbose[0] != '\0' && verbose[0] != '0')) {
            std::fprintf(ok ? stdout : stderr,
                "golden %s [%s]: max=%d (<=%d) mean=%.4f (<=%.4f) outliers(>%d)=%zu (<=%zu) "
                "alpha_err=%zu\n",
                label,
                ok ? "PASS" : "FAIL",
                delta.max_delta,
                tolerance.max_delta,
                delta.mean_delta,
                tolerance.mean_delta,
                tolerance.outlier_threshold,
                delta.outliers,
                tolerance.max_outliers,
                delta.alpha_errors);
        }
        return ok;
    }

}  // namespace golden_image

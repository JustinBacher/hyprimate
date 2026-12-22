#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "Package.hpp"

namespace hyprimate::shader::package_detail {
    // Stack nodes borrow parser keys and validation names; building a path
    // string happens only in fail(), never on a successful read. `parent`
    // composes the path, `previous` restores the outer guard on destruction;
    // a rooted index restarts composition at passes[i] when an enclosing
    // guard (e.g. a continuation) is not the manifest context of the error.
    struct RootPath {};
    struct JsonPath;
    inline thread_local const JsonPath *current_json_path = nullptr;
    struct JsonPath {
        const JsonPath *previous = current_json_path;
        const JsonPath *parent = nullptr;
        std::string_view key, child;
        std::optional<std::size_t> index;

        explicit JsonPath(std::string_view name, std::string_view nested = {})
            : parent(previous), key(name), child(nested) {
            current_json_path = this;
        }
        explicit JsonPath(std::size_t n) : parent(previous), index(n) {
            current_json_path = this;
        }
        JsonPath(std::size_t n, RootPath) : key("passes"), index(n) {
            current_json_path = this;
        }
        JsonPath(std::string_view name, RootPath) : key(name) {
            current_json_path = this;
        }
        ~JsonPath() {
            current_json_path = previous;
        }
        JsonPath(const JsonPath &) = delete;
        JsonPath &operator=(const JsonPath &) = delete;

        void append(std::string &path) const {
            if (parent) parent->append(path);
            if (index) {
                path += key;
                path += '[';
                path += std::to_string(*index);
                path += ']';
            } else {
                if (!path.empty()) path += '.';
                path += key;
                if (!child.empty()) {
                    path += '.';
                    path += child;
                }
            }
        }
    };
    using PathGuard = JsonPath;
    using IndexGuard = JsonPath;
    inline constexpr std::size_t MIB = 1024 * 1024;
    inline constexpr std::size_t MAX_SOURCE_BYTES = 4 * MIB;
    inline constexpr std::uint64_t MAX_INVOCATIONS = 4'194'304;

    [[noreturn]] void fail(const std::string &message);
    void require(bool condition, const std::string &message);
    unsigned components(ValueType type);
    void range(const Parameter &parameter, const Value &value);
    unsigned pixel_bytes(Format format);
    void validate(const Package &package);
    // Includes implicit legacy image helpers even if the linker eliminates them.
    bool shader_pass_uses_borrowed_images(const Pass &pass);
}  // namespace hyprimate::shader::package_detail

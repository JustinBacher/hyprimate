#pragma once

// Hyprland's configuration API reduced to a value registry, plus the generated configuration.
#include <any>
#include <cassert>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace {
    using HANDLE = void *;
    template <typename T>
    using SP = std::shared_ptr<T>;
    // mirrors Hyprland's makeShared, which the generated header calls.
    template <typename T, typename... Args>
    SP<T> makeShared(Args &&...args) {  // NOLINT(readability-identifier-naming)
        return std::make_shared<T>(std::forward<Args>(args)...);
    }

    // mirrors Hyprland's Config namespace used by the generated header.
    // NOLINTNEXTLINE(readability-identifier-naming)
    namespace Config {
        using BOOL = bool;
        using INTEGER = long long;
        using FLOAT = float;
        using STRING = std::string;
        // mirrors Hyprland's Config::Values namespace.
        // NOLINTNEXTLINE(readability-identifier-naming)
        namespace Values {
            struct SFloatValueOptions {
                std::optional<float> min, max = std::nullopt;
            };
            struct SIntValueOptions {
                long long min, max;
            };
            struct SStringValueOptions {
                std::function<std::expected<void, std::string>(const STRING &)> validator;
            };
            struct Entry {
                bool specified = false;
                std::function<std::expected<void, std::string>(const STRING &)> validator;
                Entry() = default;
                virtual ~Entry() = default;
                Entry(const Entry &) = default;
                Entry &operator=(const Entry &) = default;
                Entry(Entry &&) = default;
                Entry &operator=(Entry &&) = default;
            };
            std::unordered_map<std::string, Entry *> &entries() {
                static std::unordered_map<std::string, Entry *> registry;
                return registry;
            }
            template <typename T>
            struct Value : Entry {
                T current;
                template <typename... Options>
                Value(const std::string &key,
                    const char * /*description*/,
                    T initial,
                    [[maybe_unused]] Options &&...options)
                    : current(std::move(initial)) {
                    entries()[key] = this;
                    (
                        [&] {
                            if constexpr (std::is_same_v<std::remove_cvref_t<Options>,
                                              SStringValueOptions>)
                                this->validator = options.validator;
                        }(),
                        ...);
                }
                [[nodiscard]] T value() const {
                    return current;
                }
            };
            using CBoolValue = Value<bool>;
            using CIntValue = Value<long long>;
            using CFloatValue = Value<float>;
            using CStringValue = Value<std::string>;
            using CColorValue = Value<unsigned int>;
        }  // namespace Values
    }  // namespace Config
    template <typename T>
    class CConfigValue {
        std::string key;

      public:
        CConfigValue() = default;
        void bind(std::string name) {
            key = std::move(name);
        }
        explicit CConfigValue(std::string name) : key(std::move(name)) {
        }
        // mirrors Hyprland's CConfigValue::setByUser.
        // NOLINTNEXTLINE(readability-identifier-naming)
        [[nodiscard]] bool setByUser() const {
            return Config::Values::entries().at(key)->specified;
        }
    };
    // NOLINTNEXTLINE(readability-identifier-naming): mirrors Hyprland's HyprlandAPI namespace.
    namespace HyprlandAPI {
        std::size_t add_calls = 0, fail_on_call = 0;
        // mirrors HyprlandAPI::addConfigValueV2.
        template <typename T>
        // NOLINTNEXTLINE(readability-identifier-naming)
        bool addConfigValueV2(
            HANDLE /*handle*/, const SP<T> & /*value*/) {  // NOLINT(readability-identifier-naming)
            return ++add_calls != fail_on_call;
        }
    }  // namespace HyprlandAPI
}  // namespace

#define HYPRIMATE_CONFIG_FAKE_HOST
#include "hyprland_config_generated.cpp"
#undef HYPRIMATE_CONFIG_FAKE_HOST

using namespace hyprimate::config;

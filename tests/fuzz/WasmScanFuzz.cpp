// libFuzzer harness for the WebAssembly module scanner
// (src/wasm/WasmModuleScan.hpp): section framing, code bodies and expanded
// local declarations, exercised through the same pure scanner the runtime
// calls before Wasmtime compilation. No Wasmtime is linked here, and no
// guest code is instantiated or executed.
//
// Inputs are bounded generic binary spans. The span is scanned as supplied;
// when it does not already start with the valid WebAssembly header, the
// header is prepended so mutations also reach the section, body and local
// scanning past the header check instead of stopping at it.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "wasm/WasmModuleScan.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    // Real ceiling: the fuzz smoke runs cap wasm inputs at 64 KiB.
    constexpr std::size_t MaxInputBytes = 65536;
    constexpr std::array<std::uint8_t, 8> header{0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    if (size > MaxInputBytes) size = MaxInputBytes;
    const std::span<const std::byte> raw =
        size == 0 ? std::span<const std::byte>{}
                  : std::span<const std::byte>{reinterpret_cast<const std::byte *>(data), size};
    (void)hyprimate::wasm::detail::scan_module(raw);
    const bool has_header =
        size >= header.size() && std::memcmp(data, header.data(), header.size()) == 0;
    if (has_header) return 0;
    const std::size_t payload =
        size < MaxInputBytes - header.size() ? size : MaxInputBytes - header.size();
    thread_local std::vector<std::byte> prefixed;
    prefixed.resize(header.size() + payload);
    std::memcpy(prefixed.data(), header.data(), header.size());
    if (payload != 0) std::memcpy(prefixed.data() + header.size(), data, payload);
    (void)hyprimate::wasm::detail::scan_module(
        std::span<const std::byte>{prefixed.data(), prefixed.size()});
    return 0;
}

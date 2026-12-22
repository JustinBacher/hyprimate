#include <filesystem>
#include <iostream>
#include <system_error>

#include "wasm/WasmRuntime.hpp"

int main(int argc, char *const *argv) {
    if (argc < 2) {
        std::cerr << "usage: shader-wasm-module-size-tests module.wasm [...]\n";
        return 2;
    }
    bool failed = false;
    for (int i = 1; i < argc; ++i) {
        std::error_code error;
        const auto bytes = std::filesystem::file_size(argv[i], error);
        if (error) {
            std::cerr << "cannot size first-party WASM module " << argv[i] << ": "
                      << error.message() << '\n';
            failed = true;
        } else if (bytes == 0 || bytes > hyprimate::wasm::MAX_MODULE_BYTES) {
            std::cerr << "first-party WASM module outside the 1.."
                      << hyprimate::wasm::MAX_MODULE_BYTES << "-byte budget: " << argv[i] << " ("
                      << bytes << " bytes)\n";
            failed = true;
        }
    }
    return failed ? 1 : 0;
}

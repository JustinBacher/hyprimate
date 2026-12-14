#include "diagnostics/WorkerReceiptMarker.hpp"

namespace hyprimate::diagnostics::worker_receipt {
    constinit thread_local Receipt staged{}, accepted{};
    constinit thread_local std::uint32_t next_marker = 0;
    constinit thread_local Receipt dual_accepted[2]{};
    constinit thread_local std::uint64_t next_batch = 0;
}  // namespace hyprimate::diagnostics::worker_receipt

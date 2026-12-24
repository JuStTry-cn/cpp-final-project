#pragma once
#include <atomic>
#include <cstddef>
#include <functional>
#include <stdexcept>
#include <string_view>

namespace agenttrace {
// The caller owns the flag for the duration of the synchronous call. A progress
// callback runs on that same thread; the view is valid only during the callback.
using ScanProgress = std::function<void(std::size_t, std::string_view)>;
inline constexpr std::size_t scan_entry_limit = 50000;
class ScanCancelled final : public std::runtime_error {
public:
    ScanCancelled() : std::runtime_error("SCAN_CANCELLED") {}
};
inline bool scan_stopped(const std::atomic<bool>* flag) noexcept {
    return flag && flag->load(std::memory_order_relaxed);
}
inline void check_scan_stop(const std::atomic<bool>* flag) {
    if (scan_stopped(flag)) throw ScanCancelled();
}
}

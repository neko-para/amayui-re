#include "win32-shim/time_service.h"

namespace age::engine::win32_shim {
namespace {

using Ticks100ns = std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>;

std::uint64_t elapsed_100ns(std::chrono::steady_clock::time_point start) noexcept {
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto ticks = std::chrono::duration_cast<Ticks100ns>(elapsed).count();
    return ticks > 0 ? static_cast<std::uint64_t>(ticks) : 0;
}

}  // namespace

HostTimeService::HostTimeService(std::uint64_t qpc_ticks_per_second) noexcept
    : qpf_(qpc_ticks_per_second), start_(std::chrono::steady_clock::now()) {}

std::uint64_t HostTimeService::wall_100ns() const noexcept {
    const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
    const auto ticks = std::chrono::duration_cast<Ticks100ns>(since_epoch).count();
    return ticks > 0 ? static_cast<std::uint64_t>(ticks) : 0;
}

std::uint64_t HostTimeService::uptime_100ns() const noexcept {
    return elapsed_100ns(start_);
}

std::uint64_t HostTimeService::qpc() const noexcept {
    const auto elapsed =
        std::chrono::steady_clock::now() - start_;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed)
                        .count();
    if (ns <= 0) return 0;
    const auto unsigned_ns = static_cast<std::uint64_t>(ns);
    const std::uint64_t whole_seconds = unsigned_ns / 1000000000ull;
    const std::uint64_t remainder_ns = unsigned_ns % 1000000000ull;
    return whole_seconds * qpf_ + (remainder_ns * qpf_) / 1000000000ull;
}

std::uint64_t HostTimeService::qpf() const noexcept {
    return qpf_;
}

}  // namespace age::engine::win32_shim

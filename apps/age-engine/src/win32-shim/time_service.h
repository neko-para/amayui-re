#pragma once

// Module 10 (win32-shim), slice 10-S1a: injected time service and a host
// std::chrono implementation.
//
// TimeService is a port owned by the shim environment so guest-visible time
// values do not read host APIs from the wrappers. The final guest profile
// (QPC frequency, timezone, OS defaults) is NOT fixed here: the host
// implementation takes an explicit QPC frequency at construction, and tests
// inject a fixed-readout TimeService. No timezone/local-time behavior is
// implemented in this slice.

#include <chrono>
#include <cstdint>

namespace age::engine::win32_shim {

class TimeService {
public:
    virtual ~TimeService() = default;
    // 100 ns units since 1970-01-01T00:00:00Z.
    virtual std::uint64_t wall_100ns() const noexcept = 0;
    // Monotonic 100 ns units since an arbitrary origin.
    virtual std::uint64_t uptime_100ns() const noexcept = 0;
    // Monotonic performance counter; qpf() ticks per second.
    virtual std::uint64_t qpc() const noexcept = 0;
    // Performance counter frequency in ticks per second; must be > 0.
    virtual std::uint64_t qpf() const noexcept = 0;
};

// Host clock using std::chrono only (no platform conditionals). The caller
// supplies the QPC frequency explicitly; there is no default frequency and no
// legacy fixed value. The precondition is qpc_ticks_per_second > 0.
class HostTimeService final : public TimeService {
public:
    explicit HostTimeService(std::uint64_t qpc_ticks_per_second) noexcept;

    std::uint64_t wall_100ns() const noexcept override;
    std::uint64_t uptime_100ns() const noexcept override;
    std::uint64_t qpc() const noexcept override;
    std::uint64_t qpf() const noexcept override;

private:
    std::uint64_t qpf_ = 0;
    std::chrono::steady_clock::time_point start_;
};

}  // namespace age::engine::win32_shim

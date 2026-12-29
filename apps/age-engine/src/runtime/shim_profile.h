// age-engine lightweight per-shim and guest/shim wall-time profiler.
//
// Enabled via CLI `--profile` or environment variable `AGE_SHIM_PROF=1`.
// When disabled, every boundary check is a single relaxed atomic load.
#pragma once

#include <atomic>
#include <cstdint>

namespace age::runtime {

struct ShimProfSite {
    const char* name;
    std::atomic<std::uint32_t> id{0};
};

inline std::atomic<bool> g_shim_prof_on{false};

void init_shim_profile(bool enable);
void finish_and_print_shim_profile();

void shim_prof_enter_shim(ShimProfSite& site) noexcept;
void shim_prof_exit_shim(std::uint32_t id) noexcept;
void shim_prof_enter_guest() noexcept;
void shim_prof_exit_guest() noexcept;

struct ShimProfScope {
    std::uint32_t id = 0;

    explicit ShimProfScope(ShimProfSite& site) noexcept {
        if (g_shim_prof_on.load(std::memory_order_relaxed)) {
            shim_prof_enter_shim(site);
            id = site.id.load(std::memory_order_relaxed);
        }
    }

    ~ShimProfScope() noexcept {
        if (id != 0) {
            shim_prof_exit_shim(id);
        }
    }

    ShimProfScope(const ShimProfScope&) = delete;
    ShimProfScope& operator=(const ShimProfScope&) = delete;
};

struct GuestProfScope {
    bool active = false;

    GuestProfScope() noexcept {
        if (g_shim_prof_on.load(std::memory_order_relaxed)) {
            shim_prof_enter_guest();
            active = true;
        }
    }

    ~GuestProfScope() noexcept {
        if (active) {
            shim_prof_exit_guest();
        }
    }

    GuestProfScope(const GuestProfScope&) = delete;
    GuestProfScope& operator=(const GuestProfScope&) = delete;
};

}  // namespace age::runtime

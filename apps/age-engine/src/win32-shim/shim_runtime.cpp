#include "win32-shim/shim_runtime.h"

namespace age::engine::win32_shim {
namespace {

std::atomic<ShimEnv*> g_shim_env{nullptr};
std::atomic<FatalSink*> g_fatal_sink{nullptr};

}  // namespace

bool install_shim_env(ShimEnv* env) noexcept {
    if (env == nullptr) return false;
    ShimEnv* expected = nullptr;
    return g_shim_env.compare_exchange_strong(expected, env,
                                               std::memory_order_release,
                                               std::memory_order_relaxed);
}

ShimEnv* current_shim_env() noexcept {
    return g_shim_env.load(std::memory_order_acquire);
}

bool install_fatal_sink(FatalSink* sink) noexcept {
    if (sink == nullptr) return false;
    FatalSink* expected = nullptr;
    return g_fatal_sink.compare_exchange_strong(expected, sink,
                                                 std::memory_order_release,
                                                 std::memory_order_relaxed);
}

FatalSink* current_fatal_sink() noexcept {
    return g_fatal_sink.load(std::memory_order_acquire);
}

}  // namespace age::engine::win32_shim

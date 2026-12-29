#include "runtime/shim_profile.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace age::runtime {
namespace {

std::uint64_t now_ns() noexcept {
    using clock = std::chrono::steady_clock;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch())
            .count());
}

struct ProfFrame {
    enum class Kind : std::uint8_t { Guest, Shim };
    Kind kind = Kind::Guest;
    std::uint32_t site_id = 0;
    std::uint64_t t_start = 0;
    std::uint64_t child_ns = 0;
};

struct ShimStat {
    std::uint64_t calls = 0;
    std::uint64_t total_ns = 0;
    std::uint64_t self_ns = 0;
};

struct ThreadProfState {
    std::vector<ProfFrame> stack;
    std::vector<ShimStat> shims;
    std::vector<std::uint32_t> active_depth;
    std::uint64_t guest_ns = 0;
    bool registered = false;
    bool flushed = false;

    void ensure_site(std::uint32_t id) {
        if (id >= shims.size()) {
            shims.resize(static_cast<std::size_t>(id) + 1);
            active_depth.resize(static_cast<std::size_t>(id) + 1, 0);
        }
    }

    ~ThreadProfState();
};

std::mutex g_prof_mutex;
std::vector<const char*> g_site_names = {"<none>"};
std::vector<ThreadProfState*> g_threads;
std::vector<ShimStat> g_agg_flushed;
std::uint64_t g_guest_ns_flushed = 0;
std::uint64_t g_start_ns = 0;
std::uint64_t g_clock_read_ns = 0;
std::atomic<bool> g_printed{false};
std::atomic<bool> g_atexit_registered{false};

thread_local ThreadProfState t_state;

void flush_thread_locked(ThreadProfState& st) {
    if (st.flushed) {
        return;
    }
    st.flushed = true;
    g_guest_ns_flushed += st.guest_ns;
    if (st.shims.size() > g_agg_flushed.size()) {
        g_agg_flushed.resize(st.shims.size());
    }
    for (std::size_t i = 1; i < st.shims.size(); ++i) {
        g_agg_flushed[i].calls += st.shims[i].calls;
        g_agg_flushed[i].self_ns += st.shims[i].self_ns;
        g_agg_flushed[i].total_ns += st.shims[i].total_ns;
    }
}

ThreadProfState::~ThreadProfState() {
    if (!registered || flushed) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_prof_mutex);
    const std::uint64_t t1 = now_ns();
    while (!stack.empty()) {
        const ProfFrame frame = stack.back();
        stack.pop_back();
        const std::uint64_t dt = t1 > frame.t_start ? (t1 - frame.t_start) : 0;
        const std::uint64_t excl = dt > frame.child_ns ? (dt - frame.child_ns) : 0;
        if (frame.kind == ProfFrame::Kind::Shim) {
            ensure_site(frame.site_id);
            shims[frame.site_id].self_ns += excl;
            if (active_depth[frame.site_id] > 0) {
                active_depth[frame.site_id] -= 1;
                if (active_depth[frame.site_id] == 0) {
                    shims[frame.site_id].total_ns += dt;
                }
            }
        } else {
            guest_ns += excl;
        }
        if (!stack.empty()) {
            stack.back().child_ns += dt;
        }
    }
    flush_thread_locked(*this);
    g_threads.erase(std::remove(g_threads.begin(), g_threads.end(), this),
                    g_threads.end());
}

std::uint32_t register_site(ShimProfSite& site) {
    std::lock_guard<std::mutex> lock(g_prof_mutex);
    std::uint32_t id = site.id.load(std::memory_order_relaxed);
    if (id != 0) {
        return id;
    }
    id = static_cast<std::uint32_t>(g_site_names.size());
    g_site_names.push_back(site.name != nullptr ? site.name : "<unnamed>");
    site.id.store(id, std::memory_order_release);
    return id;
}

void ensure_thread_registered(ThreadProfState& st) {
    if (!st.registered) {
        std::lock_guard<std::mutex> lock(g_prof_mutex);
        g_threads.push_back(&st);
        st.registered = true;
    }
}

void measure_clock_cost() {
    constexpr int kIters = 2000;
    const std::uint64_t t0 = now_ns();
    volatile std::uint64_t sink = 0;
    for (int i = 0; i < kIters; ++i) {
        sink = now_ns();
    }
    (void)sink;
    const std::uint64_t t1 = now_ns();
    g_clock_read_ns = (t1 > t0) ? (t1 - t0) / kIters : 0;
}

}  // namespace

void init_shim_profile(bool enable) {
    if (!enable) {
        return;
    }
    bool expected = false;
    if (g_atexit_registered.compare_exchange_strong(expected, true)) {
        std::atexit(&finish_and_print_shim_profile);
    }
    g_printed.store(false, std::memory_order_relaxed);
    measure_clock_cost();
    g_start_ns = now_ns();
    g_shim_prof_on.store(true, std::memory_order_relaxed);
}

void shim_prof_enter_shim(ShimProfSite& site) noexcept {
    ensure_thread_registered(t_state);
    std::uint32_t id = site.id.load(std::memory_order_acquire);
    if (id == 0) {
        id = register_site(site);
    }
    t_state.ensure_site(id);
    t_state.shims[id].calls += 1;
    t_state.active_depth[id] += 1;
    t_state.stack.push_back(
        ProfFrame{ProfFrame::Kind::Shim, id, now_ns(), 0});
}

void shim_prof_exit_shim(std::uint32_t id) noexcept {
    if (t_state.stack.empty()) {
        return;
    }
    const std::uint64_t t1 = now_ns();
    const ProfFrame frame = t_state.stack.back();
    t_state.stack.pop_back();
    const std::uint64_t dt = t1 > frame.t_start ? (t1 - frame.t_start) : 0;
    const std::uint64_t self = dt > frame.child_ns ? (dt - frame.child_ns) : 0;
    t_state.ensure_site(id);
    t_state.shims[id].self_ns += self;
    if (t_state.active_depth[id] > 0) {
        t_state.active_depth[id] -= 1;
        if (t_state.active_depth[id] == 0) {
            t_state.shims[id].total_ns += dt;
        }
    }
    if (!t_state.stack.empty()) {
        t_state.stack.back().child_ns += dt;
    }
}

void shim_prof_enter_guest() noexcept {
    ensure_thread_registered(t_state);
    t_state.stack.push_back(
        ProfFrame{ProfFrame::Kind::Guest, 0, now_ns(), 0});
}

void shim_prof_exit_guest() noexcept {
    if (t_state.stack.empty()) {
        return;
    }
    const std::uint64_t t1 = now_ns();
    const ProfFrame frame = t_state.stack.back();
    t_state.stack.pop_back();
    const std::uint64_t dt = t1 > frame.t_start ? (t1 - frame.t_start) : 0;
    const std::uint64_t excl = dt > frame.child_ns ? (dt - frame.child_ns) : 0;
    t_state.guest_ns += excl;
    if (!t_state.stack.empty()) {
        t_state.stack.back().child_ns += dt;
    }
}

void finish_and_print_shim_profile() {
    if (!g_shim_prof_on.load(std::memory_order_relaxed)) {
        return;
    }
    bool expected = false;
    if (!g_printed.compare_exchange_strong(expected, true)) {
        return;
    }
    g_shim_prof_on.store(false, std::memory_order_relaxed);
    const std::uint64_t end_ns = now_ns();
    const std::uint64_t wall_ns = end_ns > g_start_ns ? (end_ns - g_start_ns) : 0;

    // Close any frames still open on the exiting thread (e.g. ExitProcess).
    while (!t_state.stack.empty()) {
        const ProfFrame top = t_state.stack.back();
        if (top.kind == ProfFrame::Kind::Shim) {
            shim_prof_exit_shim(top.site_id);
        } else {
            shim_prof_exit_guest();
        }
    }

    std::lock_guard<std::mutex> lock(g_prof_mutex);
    const std::size_t n_sites = g_site_names.size();
    std::vector<ShimStat> agg(n_sites);
    std::uint64_t total_guest_ns = g_guest_ns_flushed;
    std::uint64_t total_shim_self_ns = 0;
    std::uint64_t total_calls = 0;

    const std::size_t flushed_limit = std::min(n_sites, g_agg_flushed.size());
    for (std::size_t i = 1; i < flushed_limit; ++i) {
        agg[i].calls += g_agg_flushed[i].calls;
        agg[i].self_ns += g_agg_flushed[i].self_ns;
        agg[i].total_ns += g_agg_flushed[i].total_ns;
    }
    for (const ThreadProfState* st : g_threads) {
        if (st == nullptr || st->flushed) continue;
        total_guest_ns += st->guest_ns;
        const std::size_t limit = std::min(n_sites, st->shims.size());
        for (std::size_t i = 1; i < limit; ++i) {
            agg[i].calls += st->shims[i].calls;
            agg[i].self_ns += st->shims[i].self_ns;
            agg[i].total_ns += st->shims[i].total_ns;
        }
    }
    for (std::size_t i = 1; i < n_sites; ++i) {
        total_shim_self_ns += agg[i].self_ns;
        total_calls += agg[i].calls;
    }

    struct Row {
        std::size_t id;
        ShimStat stat;
    };
    std::vector<Row> rows;
    rows.reserve(n_sites);
    for (std::size_t i = 1; i < n_sites; ++i) {
        if (agg[i].calls > 0) {
            rows.push_back(Row{i, agg[i]});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.stat.self_ns != b.stat.self_ns) return a.stat.self_ns > b.stat.self_ns;
        if (a.stat.total_ns != b.stat.total_ns) return a.stat.total_ns > b.stat.total_ns;
        if (a.stat.calls != b.stat.calls) return a.stat.calls > b.stat.calls;
        return std::string(g_site_names[a.id]) < std::string(g_site_names[b.id]);
    });

    const double accounted_ms =
        static_cast<double>(total_guest_ns + total_shim_self_ns) / 1e6;
    const double instr_ms =
        static_cast<double>(2u * total_calls * g_clock_read_ns) / 1e6;
    std::fprintf(stderr,
                 "\n[shim-profile] wall=%.2fms guest=%.2fms shim_self=%.2fms "
                 "accounted=%.2fms total_calls=%llu clock_read=%lluns "
                 "est_instr=%.2fms\n",
                 static_cast<double>(wall_ns) / 1e6,
                 static_cast<double>(total_guest_ns) / 1e6,
                 static_cast<double>(total_shim_self_ns) / 1e6,
                 accounted_ms,
                 static_cast<unsigned long long>(total_calls),
                 static_cast<unsigned long long>(g_clock_read_ns),
                 instr_ms);
    std::fprintf(stderr,
                 "  %-42s %10s %10s %10s %10s %6s\n",
                 "shim", "calls", "self_ms", "total_ms", "avg_ns", "self%");
    const std::size_t show = std::min<std::size_t>(rows.size(), 40);
    for (std::size_t i = 0; i < show; ++i) {
        const Row& r = rows[i];
        const double self_ms = static_cast<double>(r.stat.self_ns) / 1e6;
        const double total_ms = static_cast<double>(r.stat.total_ns) / 1e6;
        const double avg_ns =
            r.stat.calls > 0
                ? static_cast<double>(r.stat.self_ns) / static_cast<double>(r.stat.calls)
                : 0.0;
        const double pct =
            total_shim_self_ns > 0
                ? (100.0 * static_cast<double>(r.stat.self_ns) /
                   static_cast<double>(total_shim_self_ns))
                : 0.0;
        std::fprintf(stderr,
                     "  %-42s %10llu %10.2f %10.2f %10.0f %5.1f%%\n",
                     g_site_names[r.id],
                     static_cast<unsigned long long>(r.stat.calls),
                     self_ms, total_ms, avg_ns, pct);
    }
    std::fflush(stderr);
}

}  // namespace age::runtime

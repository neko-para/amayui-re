// emulator-lift · 逐 AGE 脚本指令 profile 的实现（`--age-profile <csv>`；opt-in，缺省关）
//
// 口径与约束见 `host/age_insn_profile.h` 的头注 + `.tmp/age-insn-profile/design.md`。
// ★ 本文件只做三件事：① 每拍取时 + 记 (script_id, opcode) 的精确计数与间隔；② 在 Present
//   边界把"当前未结算的帧"落盘（含 residual / 计数校验）；③ 收档时把最后一段落盘 + 写汇总。
// ⛔ 不读 / 不写 guest（只 `rd32` 读帧身份与 opcode），⛔ 不碰 hook 表 / 插件 / 派发表。

#include "host/age_insn_profile.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/age_profile_shim.h"  // shim 时间通道（与 `core/shims.cpp` 共用 TLS）
#include "core/engine_marker.h"  // 帧身份 / PC / 名字（与 instr_hook / 控制层同一份常量）
#include "core/memory.h"
#include "core/x86.h"

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace lift {
namespace {

constexpr std::uint32_t kUnknownId = 0xFFFFFFFFu;

struct Stat {
    std::uint64_t count = 0;
    std::uint64_t total_ns = 0;  // 已归属给本 key 的"上一条 → 这一条"间隔合计（**inclusive**）
    std::uint64_t shim_ns = 0;   // 其中宿主 shim 的墙钟（`core/age_profile_shim.h` 的 TLS）
    std::uint64_t max_ns = 0;    // 单次间隔最大值（inclusive）
};

struct State {
    bool on = false;
    std::FILE* out = nullptr;
    std::string path;
    std::uint64_t min_frame_ms = 0;
    const char* clock_name = "steady_clock";
    double clock_tax_ns = 0.0;
    double clock_resolution_ns = 0.0;

    // ---- 帧内（每次 Present 清空）----
    std::unordered_map<std::uint64_t, Stat> cur;  // key = (script_id << 32) | opcode
    std::uint64_t prev_tick_ns = 0;
    std::uint64_t prev_key = 0;
    bool prev_valid = false;
    // 本帧**没有被归属给任何 opcode** 的 shim 时间（Pre-present 空档 + 帧首到第一条 dispatch）。
    std::uint64_t free_shim_ns = 0;

    // ---- 帧时钟（与 `frame-ms:` / `--profile-slow-frames` 同一把尺：`profileProcessMs`）----
    double prev_ms = 0.0;
    std::uint64_t prev_insns = 0;
    std::uint64_t last_frame = 0;

    // ---- 全轮 ----
    std::unordered_map<std::uint64_t, Stat> total;
    std::unordered_map<std::uint32_t, std::string> names;      // script_id → 名字（一次解析）
    std::unordered_map<std::uint32_t, std::uint32_t> name_tries;
    std::uint64_t frames_seen = 0;
    std::uint64_t frames_emitted = 0;
    std::uint64_t frames_skipped = 0;
    std::uint64_t dispatches_total = 0;
    std::uint64_t attributed_total_ns = 0;
    std::int64_t wall_total_ns = 0;
    std::uint64_t shim_total_ns = 0;
    std::uint64_t free_shim_total_ns = 0;
    std::uint64_t insns_total = 0;
    std::uint64_t tail_dispatches = 0;
    std::uint64_t tail_attributed_ns = 0;
    std::int64_t tail_wall_ns = 0;
    std::uint64_t tail_shim_ns = 0;
    std::uint64_t tail_free_shim_ns = 0;
    std::uint64_t tail_insns = 0;
    std::uint64_t bad_ticks = 0;
    std::uint64_t count_mismatches = 0;
};

std::atomic<bool> g_on{false};

State& state() {
    static State s;
    return s;
}

// ---------------------------------------------------------------------------------------
// 时钟：macOS 用 `mach_absolute_time`（实测取时税 ~9 ns/次，见 design.md §取时税）；
// 其它平台退回 `std::chrono::steady_clock`。⚠ 分辨率 = 计数器周期（Apple Silicon 上
// timebase 125/3 ⇒ 41.67 ns/tick），⛔ 不假装有比这更细的分辨率。
// ---------------------------------------------------------------------------------------
#if defined(__APPLE__)
std::uint64_t nowNs() {
    static const mach_timebase_info_data_t tb = [] {
        mach_timebase_info_data_t t{};
        mach_timebase_info(&t);
        return t;
    }();
    const std::uint64_t ticks = mach_absolute_time();
    return ticks * tb.numer / tb.denom;
}
void initClock(State* st) {
    st->clock_name = "mach_absolute_time";
    mach_timebase_info_data_t tb{};
    mach_timebase_info(&tb);
    st->clock_resolution_ns =
        tb.denom == 0 ? 0.0 : static_cast<double>(tb.numer) / static_cast<double>(tb.denom);
}
#else
std::uint64_t nowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}
void initClock(State* st) {
    st->clock_name = "steady_clock";
    st->clock_resolution_ns = 1.0;
}
#endif

/** 取时税实测（与 `AotHost::beginProfile` 同一口径：2000 次，steady_clock 包住）。 */
void calibrateClock(State* st) {
    constexpr int kReps = 2000;
    volatile std::uint64_t sink = 0;
    const auto c0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kReps; ++i) sink ^= nowNs();
    const auto c1 = std::chrono::steady_clock::now();
    const double total_ns = std::chrono::duration<double, std::nano>(c1 - c0).count();
    st->clock_tax_ns = total_ns / static_cast<double>(kReps);
    (void)sink;
}

// ---------------------------------------------------------------------------------------
// guest 身份读（只读；与 `instr_hook.cpp` 的 `sampleFrame` 读同一组偏移，但只读本模块需要的）
// ---------------------------------------------------------------------------------------
bool rd32(const GuestMemory& mem, std::uint32_t ea, std::uint32_t* out) {
    if (!mem.committed(ea, 4u)) return false;
    *out = mem.rd32(ea);
    return true;
}

std::uint64_t makeKey(std::uint32_t script_id, std::uint32_t opcode) {
    return (static_cast<std::uint64_t>(script_id) << 32) | static_cast<std::uint64_t>(opcode);
}
std::uint32_t keyScript(std::uint64_t key) { return static_cast<std::uint32_t>(key >> 32); }
std::uint32_t keyOpcode(std::uint64_t key) { return static_cast<std::uint32_t>(key & 0xFFFFFFFFu); }

/** 名字只在**首次见到该 script_id** 时解析一次（`MarkerSampler` 的两次字符串分配不在热路径上）。 */
void resolveName(State& st, X86& cpu, std::uint32_t script_id) {
    if (script_id == kUnknownId || st.names.count(script_id) != 0) return;
    std::uint32_t& tries = st.name_tries[script_id];
    if (tries >= 4) return;  // 读不到就退化成 `id:0x…`，⛔ 不每拍重试
    ++tries;
    if (cpu.mem == nullptr) return;
    MarkerSampler sampler;
    MarkerSample sample = sampler.sampleIdentity(*cpu.mem);
    if (!sample.valid || sample.id != script_id) return;
    sampler.resolveName(*cpu.mem, &sample);
    if (!sample.name.empty()) st.names.emplace(script_id, std::move(sample.name));
}

/** 当前派发点的身份（pc 上的 opcode + 当前帧的脚本 id）。读不到 ⇒ kUnknown（仍然计数）。 */
std::uint64_t identify(State& st, X86& cpu) {
    std::uint32_t script_id = kUnknownId;
    std::uint32_t opcode = kUnknownId;
    GuestMemory* mem = cpu.mem;
    if (mem != nullptr) {
        std::uint32_t engine = 0;
        std::uint32_t cur = 0;
        std::uint32_t frame = 0;
        std::uint32_t pc = 0;
        std::uint32_t id = 0;
        bool ok = rd32(*mem, kEngineSingletonGlobal, &engine) && engine != 0 &&
                  rd32(*mem, engine + kEngineCurOffset, &cur) && cur < kFrameCount;
        if (ok) {
            frame = engine + kEngineFrameBase + kFrameStride * cur;
            ok = rd32(*mem, frame + kFrameIdentityOffset, &id) &&
                 rd32(*mem, frame + kFramePcOffset, &pc);
        }
        if (ok) {
            script_id = id;
            resolveName(st, cpu, script_id);
            std::uint32_t op = 0;
            if (rd32(*mem, pc, &op)) opcode = op;
        }
    }
    if (script_id == kUnknownId) st.bad_ticks += 1;
    return makeKey(script_id, opcode);
}

/** 按值返回（只在写行 / 排序时调用，⛔ 不在热路径）：避免两个未解析 id 共用一份 thread_local。 */
std::string nameOf(const State& st, std::uint32_t script_id) {
    auto it = st.names.find(script_id);
    if (it != st.names.end()) return it->second;
    if (script_id == kUnknownId) return "<unknown>";
    // 名字解析不到：用 `id:0x%08X`（与 `MarkerSample` 的降级口径同形）。
    char buf[32];
    std::snprintf(buf, sizeof buf, "id:0x%08X", script_id);
    return buf;
}

void writeCsvField(std::FILE* out, const std::string& s) {
    const bool quote = s.find_first_of(",\"\r\n") != std::string::npos;
    if (!quote) {
        std::fwrite(s.data(), 1, s.size(), out);
        return;
    }
    std::fputc('"', out);
    for (const char c : s) {
        if (c == '"') std::fputc('"', out);
        std::fputc(c, out);
    }
    std::fputc('"', out);
}

struct Row {
    std::uint64_t key = 0;
    Stat stat;
};

void writeFrameHeader(std::FILE* out, std::uint64_t frame, bool partial, double wall_ms,
                      std::uint64_t insns, std::uint64_t attributed_ns, std::int64_t residual_ns,
                      std::uint64_t dispatches, std::uint64_t shim_ns, std::uint64_t free_shim_ns) {
    const std::uint64_t guest_ns = attributed_ns > shim_ns ? attributed_ns - shim_ns : 0;
    std::fprintf(out,
                 "frame,%" PRIu64 ",%d,%.3f,%" PRIu64 ",%" PRIu64 ",%" PRId64 ",%" PRIu64
                 ",,,,0,0,0.0,0,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
                 frame, partial ? 1 : 0, wall_ms, insns, attributed_ns, residual_ns, dispatches,
                 shim_ns, guest_ns, free_shim_ns);
}

void writeOpcodeRows(State& st, std::uint64_t frame, bool partial, double wall_ms,
                     std::uint64_t insns, std::uint64_t attributed_ns, std::int64_t residual_ns,
                     std::uint64_t dispatches, const std::vector<Row>& rows) {
    std::FILE* out = st.out;
    for (const Row& row : rows) {
        const std::uint32_t sid = keyScript(row.key);
        const std::uint32_t op = keyOpcode(row.key);
        const std::string name = nameOf(st, sid);
        const double avg = row.stat.count == 0
                               ? 0.0
                               : static_cast<double>(row.stat.total_ns) /
                                     static_cast<double>(row.stat.count);
        const std::uint64_t row_guest =
            row.stat.total_ns > row.stat.shim_ns ? row.stat.total_ns - row.stat.shim_ns : 0;
        std::fprintf(out, "opcode,%" PRIu64 ",%d,%.3f,%" PRIu64 ",%" PRIu64 ",%" PRId64 ",%" PRIu64
                          ",",
                     frame, partial ? 1 : 0, wall_ms, insns, attributed_ns, residual_ns, dispatches);
        writeCsvField(out, name);
        std::fprintf(out,
                     ",%" PRIu32 ",%" PRIu32 ",%" PRIu64 ",%" PRIu64 ",%.1f,%" PRIu64 ",%" PRIu64
                     ",%" PRIu64 ",0\n",
                     sid, op, row.stat.count, row.stat.total_ns, avg, row.stat.max_ns,
                     row.stat.shim_ns, row_guest);
    }
}

/** 把当前帧 / 尾段落盘（`partial=true` = 最后一帧 Present 之后执行的指令）。 */
void flushFrame(State& st, std::uint64_t frame, bool partial, double now_ms, std::uint64_t insns) {
    const double wall_ms = now_ms - st.prev_ms;
    const std::uint64_t free_shim = st.free_shim_ns;
    st.free_shim_ns = 0;
    const std::uint64_t insns_delta = insns >= st.prev_insns ? insns - st.prev_insns : 0;
    st.prev_ms = now_ms;
    st.prev_insns = insns;
    const std::int64_t wall_ns =
        static_cast<std::int64_t>(wall_ms > 0.0 ? wall_ms * 1.0e6 : 0.0);

    std::uint64_t dispatches = 0;
    std::uint64_t attributed = 0;
    std::uint64_t shim_sum = 0;
    std::vector<Row> rows;
    rows.reserve(st.cur.size());
    for (const auto& [key, stat] : st.cur) {
        rows.push_back(Row{key, stat});
        dispatches += stat.count;
        attributed += stat.total_ns;
        shim_sum += stat.shim_ns;
    }
    st.cur.clear();
    st.prev_valid = false;

    // 计数校验：逐 opcode 行的 count 之和 == 本帧 dispatch 数（结构上恒成立；这里只是留读数）。
    std::uint64_t row_sum = 0;
    for (const Row& row : rows) row_sum += row.stat.count;
    if (row_sum != dispatches) st.count_mismatches += 1;

    // 全局账（**所有帧**都进，包括被 `--age-profile-min-frame-ms` 过滤掉的帧）。
    for (const Row& row : rows) {
        Stat& g = st.total[row.key];
        g.count += row.stat.count;
        g.total_ns += row.stat.total_ns;
        if (row.stat.max_ns > g.max_ns) g.max_ns = row.stat.max_ns;
    }
    if (partial) {
        st.tail_dispatches += dispatches;
        st.tail_attributed_ns += attributed;
        st.tail_wall_ns += wall_ns;
        st.tail_shim_ns += shim_sum;
        st.tail_free_shim_ns += free_shim;
        st.tail_insns += insns_delta;
    } else {
        st.frames_seen += 1;
        st.dispatches_total += dispatches;
        st.attributed_total_ns += attributed;
        st.shim_total_ns += shim_sum;
        st.free_shim_total_ns += free_shim;
        st.wall_total_ns += wall_ns;
        st.insns_total += insns_delta;
        st.last_frame = frame;
    }

    const bool emit = partial ? dispatches != 0
                              : (st.min_frame_ms == 0 ||
                                 wall_ms >= static_cast<double>(st.min_frame_ms));
    if (!emit) {
        // `frames_skipped` 只数**被阈值过滤掉的真实帧**；空尾段不是一帧。
        if (!partial) st.frames_skipped += 1;
        return;
    }
    st.frames_emitted += 1;

    std::sort(rows.begin(), rows.end(), [&st](const Row& a, const Row& b) {
        if (a.stat.total_ns != b.stat.total_ns) return a.stat.total_ns > b.stat.total_ns;
        if (a.stat.count != b.stat.count) return a.stat.count > b.stat.count;
        const std::uint32_t sa = keyScript(a.key);
        const std::uint32_t sb = keyScript(b.key);
        if (sa != sb) return nameOf(st, sa) < nameOf(st, sb);
        return keyOpcode(a.key) < keyOpcode(b.key);
    });
    const std::int64_t residual_ns =
        wall_ns - static_cast<std::int64_t>(attributed);
    writeFrameHeader(st.out, frame, partial, wall_ms, insns_delta, attributed, residual_ns,
                     dispatches, shim_sum, free_shim);
    writeOpcodeRows(st, frame, partial, wall_ms, insns_delta, attributed, residual_ns, dispatches,
                    rows);
}

void writeTotals(State& st) {
    std::FILE* out = st.out;
    const std::uint64_t attributed_all = st.attributed_total_ns + st.tail_attributed_ns;
    const std::uint64_t shim_all = st.shim_total_ns + st.tail_shim_ns;
    const std::uint64_t free_shim_all = st.free_shim_total_ns + st.tail_free_shim_ns;
    const std::int64_t residual =
        st.wall_total_ns + st.tail_wall_ns - static_cast<std::int64_t>(attributed_all);
    const double wall_ms =
        static_cast<double>(st.wall_total_ns + st.tail_wall_ns) / 1.0e6;
    // `kind=total` 行：frame 级列 = 全轮合计（含尾段）；script/opcode 留空。
    std::fprintf(out, "total,0,0,%.3f,%" PRIu64 ",%" PRIu64 ",%" PRId64 ",%" PRIu64
                      ",,,,0,0,0.0,0,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
                 wall_ms, st.insns_total + st.tail_insns, attributed_all, residual,
                 st.dispatches_total + st.tail_dispatches, shim_all,
                 attributed_all > shim_all ? attributed_all - shim_all : 0, free_shim_all);

    std::vector<Row> rows;
    rows.reserve(st.total.size());
    for (const auto& [key, stat] : st.total) rows.push_back(Row{key, stat});
    std::sort(rows.begin(), rows.end(), [&st](const Row& a, const Row& b) {
        if (a.stat.total_ns != b.stat.total_ns) return a.stat.total_ns > b.stat.total_ns;
        if (a.stat.count != b.stat.count) return a.stat.count > b.stat.count;
        const std::uint32_t sa = keyScript(a.key);
        const std::uint32_t sb = keyScript(b.key);
        if (sa != sb) return nameOf(st, sa) < nameOf(st, sb);
        return keyOpcode(a.key) < keyOpcode(b.key);
    });
    // `kind=total-opcode` 行：只有 count / total_ns / avg_ns / max_ns 有意义（frame 级列留 0）。
    for (const Row& row : rows) {
        const std::uint32_t sid = keyScript(row.key);
        const std::uint32_t op = keyOpcode(row.key);
        const double avg = row.stat.count == 0
                               ? 0.0
                               : static_cast<double>(row.stat.total_ns) /
                                     static_cast<double>(row.stat.count);
        const std::uint64_t row_guest =
            row.stat.total_ns > row.stat.shim_ns ? row.stat.total_ns - row.stat.shim_ns : 0;
        std::fprintf(out, "total-opcode,0,0,0.000,0,0,0,0,");
        writeCsvField(out, nameOf(st, sid));
        std::fprintf(out,
                     ",%" PRIu32 ",%" PRIu32 ",%" PRIu64 ",%" PRIu64 ",%.1f,%" PRIu64 ",%" PRIu64
                     ",%" PRIu64 ",0\n",
                     sid, op, row.stat.count, row.stat.total_ns, avg, row.stat.max_ns,
                     row.stat.shim_ns, row_guest);
    }
}

}  // namespace

bool ageInsnProfileActive() { return g_on.load(std::memory_order_relaxed); }

bool ageInsnProfileBegin(const std::string& path, std::uint64_t min_frame_ms, double now_ms,
                         std::uint64_t insns, std::string* err) {
    State& st = state();
    if (st.on) {
        if (err != nullptr) *err = "already_on";
        return false;
    }
    if (path.empty()) {
        if (err != nullptr) *err = "empty_path";
        return false;
    }
    std::FILE* out = std::fopen(path.c_str(), "wb");
    if (out == nullptr) {
        if (err != nullptr) *err = std::string("open_failed: ") + path;
        return false;
    }
    // 重置全轮状态（`run()` 可被调多轮；⛔ 上一轮的账不许漏进来）。
    st = State{};
    st.on = true;
    st.out = out;
    st.path = path;
    st.min_frame_ms = min_frame_ms;
    st.prev_ms = now_ms;
    st.prev_insns = insns;
    st.cur.reserve(4096);
    st.total.reserve(4096);
    st.names.reserve(64);
    initClock(&st);
    calibrateClock(&st);
    t_ageProfileShimNs = 0;
    g_ageProfileShimOn.store(true, std::memory_order_relaxed);

    std::fprintf(out, "# age-insn-profile v1\n");
    std::fprintf(out, "# clock=%s tax_ns=%.2f resolution_ns=%.2f min_frame_ms=%" PRIu64 "\n",
                 st.clock_name, st.clock_tax_ns, st.clock_resolution_ns, st.min_frame_ms);
    std::fprintf(out,
                 "# time attribution: interval(prev hook -> this hook) is charged to the PREVIOUS "
                 "instruction; frame/present gaps are dropped into residual_ns\n");
    std::fprintf(out,
                 "kind,frame,partial,wall_ms,insns,attributed_ns,residual_ns,dispatches,script,"
                 "script_id,opcode,count,total_ns,avg_ns,max_ns,shim_ns,guest_ns,"
                 "unattributed_shim_ns\n");
    std::fflush(out);
    g_on.store(true, std::memory_order_relaxed);
    return true;
}

void ageInsnProfileTick(X86& cpu) {
    State& st = state();
    if (!st.on) return;
    // ★ 取时必须是本函数的第一件事：下面 identify / 哈希表更新都算进**下一条**指令的区间。
    const std::uint64_t now = nowNs();
    // ★ 取走自上一拍以来 `shims.cpp` 累加的宿主 shim 墙钟（与 dt 同一个区间；见 core 头注）。
    const std::uint64_t shim_ns = t_ageProfileShimNs;
    t_ageProfileShimNs = 0;
    if (st.prev_valid) {
        const std::uint64_t dt = now >= st.prev_tick_ns ? now - st.prev_tick_ns : 0;
        Stat& prev = st.cur[st.prev_key];
        prev.total_ns += dt;
        prev.shim_ns += shim_ns;
        if (dt > prev.max_ns) prev.max_ns = dt;
    } else {
        // 本帧第一条 dispatch 之前（或帧边界之后）的 shim：不属于任何 opcode ⇒ 帧级单列。
        st.free_shim_ns += shim_ns;
    }
    const std::uint64_t key = identify(st, cpu);
    st.cur[key].count += 1;
    st.prev_key = key;
    st.prev_tick_ns = now;
    st.prev_valid = true;
}

void ageInsnProfileFrame(std::uint64_t frame, double now_ms, std::uint64_t insns) {
    State& st = state();
    if (!st.on) return;
    // 帧边界：上一条指令 → Present 之间的 shim（含 Present 自己）**丢弃**（计入 residual），
    // 但单独记进本帧的 `unattributed_shim_ns`（便于把"宿主 70%"这一格直接读出来）。
    st.free_shim_ns += t_ageProfileShimNs;
    t_ageProfileShimNs = 0;
    flushFrame(st, frame, /*partial=*/false, now_ms, insns);
}

void ageInsnProfileFinish(double now_ms, std::uint64_t insns) {
    State& st = state();
    if (!st.on) return;
    st.free_shim_ns += t_ageProfileShimNs;
    t_ageProfileShimNs = 0;
    // 最后一帧 Present 之后执行的脚本指令：作为 `partial=1` 的一段落盘（计数仍然精确）。
    flushFrame(st, st.last_frame + 1, /*partial=*/true, now_ms, insns);
    writeTotals(st);

    const std::uint64_t attributed_all = st.attributed_total_ns + st.tail_attributed_ns;
    const std::uint64_t shim_all = st.shim_total_ns + st.tail_shim_ns;
    const std::uint64_t free_shim_all = st.free_shim_total_ns + st.tail_free_shim_ns;
    const std::uint64_t guest_all = attributed_all > shim_all ? attributed_all - shim_all : 0;
    const std::int64_t residual_ns =
        st.wall_total_ns + st.tail_wall_ns - static_cast<std::int64_t>(attributed_all);
    std::fprintf(st.out,
                 "# summary frames=%" PRIu64 " emitted=%" PRIu64 " skipped=%" PRIu64
                 " dispatches=%" PRIu64 " attributed_ns=%" PRIu64 " shim_ns=%" PRIu64
                 " guest_ns=%" PRIu64 " unattributed_shim_ns=%" PRIu64 " frame_wall_ns=%" PRId64
                 " residual_ns=%" PRId64 " tail_dispatches=%" PRIu64
                 " tail_attributed_ns=%" PRIu64 " tail_shim_ns=%" PRIu64
                 " tail_wall_ns=%" PRId64
                 " bad_ticks=%" PRIu64 " count_mismatches=%" PRIu64 " clock=%s tax_ns=%.2f\n",
                 st.frames_seen, st.frames_emitted, st.frames_skipped,
                 st.dispatches_total + st.tail_dispatches, attributed_all, shim_all, guest_all,
                 free_shim_all, st.wall_total_ns, residual_ns, st.tail_dispatches, st.tail_attributed_ns,
                 st.tail_shim_ns, st.tail_wall_ns, st.bad_ticks, st.count_mismatches,
                 st.clock_name, st.clock_tax_ns);
    std::fprintf(st.out, "# end\n");
    std::fflush(st.out);
    std::fclose(st.out);

    const double attributed_ms = static_cast<double>(attributed_all) / 1.0e6;
    const double shim_ms = static_cast<double>(shim_all) / 1.0e6;
    const double wall_ms = static_cast<double>(st.wall_total_ns + st.tail_wall_ns) / 1.0e6;
    std::printf(
        "age-profile: file=%s frames=%" PRIu64 " emitted=%" PRIu64 " skipped=%" PRIu64
        " dispatches=%" PRIu64 " attributed_ms=%.1f shim_ms=%.1f guest_ms=%.1f"
        " unattributed_shim_ms=%.1f wall_ms=%.1f residual_ms=%.1f"
        " tail_dispatches=%" PRIu64 " count_mismatches=%" PRIu64 " clock=%s tax_ns=%.2f\n",
        st.path.c_str(), st.frames_seen, st.frames_emitted, st.frames_skipped,
        st.dispatches_total + st.tail_dispatches, attributed_ms, shim_ms,
        attributed_ms - shim_ms, static_cast<double>(free_shim_all) / 1.0e6, wall_ms,
        wall_ms - attributed_ms, st.tail_dispatches,
        st.count_mismatches, st.clock_name, st.clock_tax_ns);
    std::fflush(stdout);

    st = State{};
    g_ageProfileShimOn.store(false, std::memory_order_relaxed);
    t_ageProfileShimNs = 0;
    g_on.store(false, std::memory_order_relaxed);
}

}  // namespace lift

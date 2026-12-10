#include "host/instr_hook.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>

#include "core/engine_marker.h"   // 脚本身份（id → 名字）与位置公式的唯一来源
#include "core/memory.h"
#include "core/script_index.h"    // Phase 2b：命中物化的 `id → 名字`（启动索引，只读）
#include "host/age_insn_profile.h"  // `--age-profile`：每条脚本指令的精确计数 / 间隔（缺省关）
#include "host/value_codec.h"     // int 槽是 ENC/DEC 编码的
#include "core/x86.h"

namespace lift {
namespace {

// ---- guest 状态偏移（与 `engine_marker.h` / `age-format` 的 FRAME_LAYOUT 同一份事实）----
constexpr std::uint32_t kEngineSingletonGlobal = 0x0055E1BCu;
constexpr std::uint32_t kEngineCurOffset = 0x0005D880u;
constexpr std::uint32_t kFrameBase = 0x0005D894u;
constexpr std::uint32_t kFrameStride = 0x00000078u;
constexpr std::uint32_t kFrameBodyBaseOffset = 0x00000000u;
constexpr std::uint32_t kFramePcOffset = 0x00000004u;
constexpr std::uint32_t kFrameArgOffset = 0x0000003Cu;
constexpr std::uint32_t kFrameCount = 40u;
constexpr std::uint32_t kLocalScriptHeaderLen = 0x0000003Cu;  // 同 `lift::kScriptHeaderLen`（本文件别名，避免同名歧义）
constexpr std::uint32_t kMaxScriptBodyBytes = 0x01000000u;

constexpr std::uint32_t kLocalIntCount = 0x00000008u;
constexpr std::uint32_t kLocalIntBase = 0x00000020u;
constexpr std::uint32_t kLocalPtrCount = 0x00000014u;
constexpr std::uint32_t kLocalPtrBase = 0x0000002Cu;

constexpr std::uint32_t kGlobalIntBase = 0x0005D800u;   // `GLOBAL_SLOTS.base.int`
constexpr std::uint32_t kGlobalIntCount = 0x0005D7E8u;  // `GLOBAL_SLOTS.count.int`
constexpr std::uint32_t kCodecKeyOffset = 0x0005EC8Cu;

/** 一次命中的现场（只在 probe 内部用）。 */
struct Frame {
    std::uint32_t engine = 0;
    std::uint32_t cur = 0;
    std::uint32_t id = 0;
    std::uint32_t pos = 0;
    std::uint32_t pc = 0;  // ★ S2a：命中分发要在 PC 上读 opcode（`InstrHit::opcode`）
    // ★ scriptlet：`帧 +0x00` 的脚本体基址。入口那条 jmp 的 raw 要换算成 `(slot − body) >>> 2`；
    //   ⛔ 不用 `pc − pos + 0x3C` 反推（`pos` 只在 `body` 有效时才填）。
    std::uint32_t body = 0;
    // ★ S2c：opcode 的读闸门（`{opcode}` 订阅存在 / 命中后要 materialize）与读到的值。
    std::uint32_t opcode = 0;
    bool opcode_ok = false;
    std::uint32_t int_base = 0;
    std::uint32_t int_count = 0;
    std::uint32_t ptr_base = 0;
    std::uint32_t ptr_count = 0;
    std::uint32_t key = 0;
    bool has_key = false;
    // ★ S2c：脚本名缓存 —— 一次派发**最多**解析一次（`MarkerSampler::sampleIdentity` + `resolveName`）。
    //   `{script}` / 未缓存的 `script_id` 匹配都靠它；`InstrHit::script`（= Tick.now.script）也取它。
    bool name_tried = false;
    bool name_ok = false;
    std::string name;
};

struct Entry {
    std::uint32_t id = 0;
    // ★ S0：归属（`PluginHost` 传本 Run 的序号）⇒ Run 收口能只撤自己那批（见 `instrHookReleaseOwner`）。
    std::uint64_t owner = 0;
    // ★ S2c：用途 + 形状（去重 / 链 / matching 各读自己那几位；见头文件的三种 kind）。
    InstrHookKind hook_kind = InstrHookKind::Sub;
    InstrHookForm form = InstrHookForm::Pos;
    std::string script;
    // ★ Phase 2a：登记期解析出来的脚本 id（`InstrHookWhere::script_id`）。
    //   ★ 不变式（复审 F6）：**`script_id != kNoScriptId` ⇒ `script` 非空**。`matchEntry` 的顺序是
    //     "有 id 只比整数、否则非空名字才判身份"；若将来出现 `script_id != kNoScriptId && script == ""`
    //     的写者，语义会从"不判身份"变成"必须 `f.id == script_id`"—— ⛔ 那是静默改语义。
    //     `kNoScriptId` = 还没解析（**只**在退路 / 旧夹具里出现；Phase 2b 的门会因此保守走慢路径）。
    std::uint32_t script_id = kNoScriptId;
    std::uint32_t pos = 0;        // Pos（其余 form 保持 0 —— form 决定哪个字段有意义）
    std::uint32_t lo = 0;         // Range
    std::uint32_t hi = 0;         // Range
    std::uint32_t opcode = 0;     // Opcode
    // 读数
    std::uint64_t hits = 0;
    std::uint32_t last_id = 0;
    // ★ S2c-2：本拍命中的序号（`instrHookScriptlet` 的 `not_hit` 判据用；与 `State::probe_serial`
    //   相等 ⇒ "这条 entry 本拍命中"）。
    std::uint64_t hit_serial = 0;
    // ② 读（采样清单 + 最近一次读数）
    std::vector<std::uint32_t> cap_ints;
    std::vector<std::uint32_t> cap_ptrs;
    std::vector<std::uint32_t> last_ints;
    std::vector<std::uint32_t> last_ptrs;
    std::vector<std::uint32_t> last_targets;
    // ★ Phase 1：操作数求值（第 i 个操作数 = `last_ops[i]`；bit i of `last_ops_ok`）。
    std::uint32_t cap_ops = 0;
    std::vector<std::uint32_t> last_ops;
    std::uint32_t last_ops_ok = 0;
};

// =====================================================================================
// ★ 2026-12-10 Phase 2b（设计 §3.2–§3.4 / §4）：**O(1) BIN/opcode 门**
//
// 目的 = 把"每条脚本指令先采 10 格再逐条 matchEntry"换成"先采 3 格 → 查这本 BIN 有没有人在等
// → 有才继续采"。门必须**精确**：`pass ⟺ 这一拍至少一条 Entry 会命中`（在 id/pos/opcode 可读的
// 前提下）—— 点集 / 临时 range / opcode 掩码 / `any_pos` 四者取或，再与全局 `{opcode}` 取或。
//
// ★ **并发 = L0 单线程**（设计 §7.2）：`lift_instr_hook` 在 `cpu.audio_feeder` 早退 ⇒ probe 与
//   注册点都在主线程 ⇒ 门**没有**原子 / 锁 / seqlock（⛔ 不要加）。
// ★ 编辑点（`AddEx` / `Remove` / `ReleaseOwner` / `Clear`）整表 `rebuildGate`：用户 2026-12-10
//   第二版裁决"编辑部分可以接受做额外工作"，优化只压在**未命中路径**上。
// =====================================================================================

constexpr std::uint32_t kOpmaskWords = 32;  // 1024 位（128 B / 槽）；`where.opcode` 是 32 位，
                                            // 引擎派发表是 1024 槽 ⇒ ⛔ 不许截到 256 位（静默永不命中）
constexpr std::uint32_t kOpmaskBits = kOpmaskWords * 32u;
constexpr std::uint32_t kGateProbeLimit = 3;  // 开放寻址的探测上限（load ≤ 0.5 ⇒ 正常 ≤2 步）

/** 一条 `{script,pos}` 订阅（`ctx.at` 的 pos 形；`once` 的区间不进这里）。 */
struct GatePoint {
    std::uint32_t pos = 0;
    std::uint32_t entry_id = 0;  // 诊断 / 将来按条目撤销（门判定只比 pos）
};
/** 一条 `once` / `waitAny` 的 `{script,lo,hi}` 臂（**临时侧**；命中即撤）。 */
struct GateTempRange {
    std::uint32_t lo = 0;
    std::uint32_t hi = 0;
    std::uint32_t entry_id = 0;
};

/** 一个 BIN 的门槽（只为"有订阅的 script_id"建）。 */
struct BinSlot {
    std::uint32_t script_id = kNoScriptId;  // 诊断（哈希冲突时二次确认）
    bool any_pos = false;                   // 有"既无 pos 也无 opcode"的条目（只有 `InstrHookForm::Script`）
    bool has_opcode = false;                // `opmask` 非全 0 的便宜判据（= 有 `{script,opcode}`）
    std::uint32_t opmask[kOpmaskWords] = {};
    std::vector<GatePoint> points;      // 按 pos 升序；**n_bin < 10**（典型 1–3）
    std::vector<GateTempRange> ranges;  // 按 lo 升序；只给 `once` / `waitAny`，典型 0–1 条
};

/** 整张门（只在主线程读写；rebuild 时整表重填）。 */
struct InstrGate {
    // ★ **唯一退路**：name-only 条目（`script_id == kNoScriptId`）/ `opcode ≥ 1024` 放不下 /
    //   哈希探测超上限 ⇒ true ⇒ probe 走 `probeSlowPath`（旧全量 probe，名字匹配，慢但正确）。
    bool index_untrusted = false;
    std::uint32_t n_slots = 0;
    std::uint32_t hash_mask = 0;        // = hash_.size() - 1（2 的幂 - 1）
    std::vector<BinSlot> slots;         // 大小 = n_slots（首次出现顺序）
    std::vector<std::uint32_t> hash_;   // 开放寻址：0 = 空，否则 `slot + 1`
    bool global_has_opcode = false;     // 有 `{opcode}`（**无 script**）
    std::uint32_t opmask_global[kOpmaskWords] = {};
};

bool opmaskTest(const std::uint32_t* mask, std::uint32_t bit) {
    // ★ 边界防御（复审 C · F1）：注册期 `{opcode} >= 1024` 已让 `gate.index_untrusted`（保守退路），
    //   但运行期 `rd32(pc)` 可能读到任意 32 位值（脚本体不是可信数据）⇒ 这里再夹一道，
    //   ⛔ 不许用越界下标读掩码。合法 opcode（< 1024）的匹配行为一字不变。
    if (bit >= kOpmaskWords * 32u) return false;
    return ((mask[bit >> 5u] >> (bit & 31u)) & 1u) != 0;
}

void opmaskSet(std::uint32_t* mask, std::uint32_t bit) {
    mask[bit >> 5u] |= (1u << (bit & 31u));
}

/** 探测超上限的**一次性** stderr（⛔ 不静默漏命中；也不逐拍刷）。 */
void warnGateProbeOnce() {
    static bool warned = false;
    if (warned) return;
    warned = true;
    std::fprintf(stderr,
                 "[instr-gate] 哈希探测超过 %u 步（建表逻辑异常）⇒ 这一次查表按 miss 处理\n",
                 static_cast<unsigned>(kGateProbeLimit));
    std::fflush(stderr);
}

/**
 * 热路径唯一一次查表：`h = id * 2654435761u & mask`，最多 `kGateProbeLimit` 次线性探测。
 * 空桶 / 探测超限 ⇒ -1。★ 超限不该发生（rebuild 会把触发它的表标成 `index_untrusted`）；
 * 真发生了也⛔ 不静默 —— 打一次 stderr。
 */
int gateSlotOf(const InstrGate& g, std::uint32_t id) {
    if (g.n_slots == 0 || g.hash_.empty()) return -1;
    std::uint32_t h = (id * 2654435761u) & g.hash_mask;
    for (std::uint32_t probe = 0; probe < kGateProbeLimit; ++probe, h = (h + 1u) & g.hash_mask) {
        const std::uint32_t e = g.hash_[h];
        if (e == 0) return -1;  // 空桶 ⇒ 没有订阅
        if (g.slots[e - 1u].script_id == id) return static_cast<int>(e - 1u);
    }
    warnGateProbeOnce();
    return -1;
}

/** 建表期用：按 `script_id` 找已分配的槽（O(n_slots)，n<10；⛔ 不进热路径）。 */
int gateSlotOfBuild(const InstrGate& g, std::uint32_t id) {
    for (std::uint32_t i = 0; i < g.n_slots; ++i) {
        if (g.slots[i].script_id == id) return static_cast<int>(i);
    }
    return -1;
}

// ★ 2026-12-10（§13.3.3）：scriptlet 的**唯一**一次重定向。单槽、私有、只写入口 `0x8C jmp` 的
//   `pc+8`（raw 操作数）、只活一拍。为什么必须保留（⛔ 不是通用 patch 的残党）：
//   payload 必须在 guest VM 里用当前帧执行 ⇒ 唯一入口是让 PC 进 arena 槽；而入口 raw 必须在
//   **下一条脚本指令派发前**改回原值（不改回 = 每次走到那个 jmp 都重新进 arena，无限重入）。
//   payload 的白名单 4 种 op 写不了脚本体 ⇒ 没法让它自己恢复。
//   ⛔ 没有通用目标（local / global / 任意操作数）、没有多槽、没有同址合并、没有每 entry 账。
struct ScriptletRedirect {
    bool armed = false;
    std::uint32_t addr = 0;     // = 入口 jmp 的 `pc + 8`（raw 操作数）
    std::uint32_t raw = 0;      // 入口原 raw（恢复目标）
    std::uint32_t written = 0;  // 我写进去的 delta（恢复前比对它 = CAS）
};

// ★ scriptlet（POC）：一层正在执行的 scratch。`frame_cur` = 创建它的**帧序号**（`engine+0x5D880`）：
//   离开 arena 时只有"创建者帧自己"的层才算结束；`call-script` 切到子帧（`cur` 变了）时必须
//   保留父层 —— 否则 INFOIT 一跑，ALCHEMY 那层就被提前释放（尾条 jmp 还在，但槽可被别人复用）。
struct ScriptletActive {
    std::uint32_t slot = 0;
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    std::uint32_t frame_cur = 0;
};

struct State {
    std::vector<Entry> entries;
    // ★ 2026-12-10（§13.3.3）：scriptlet 的单槽入口重定向（唯一剩下的一次性 guest 写）。
    ScriptletRedirect redirect;
    // ★ Phase 2b（§3.2–§3.4）：O(1) 门。**只在主线程读写**（L0；见门注释），无原子 / 无锁。
    InstrGate gate;
    // ★ Phase 2b（§3.1 / §6.2）：启动期脚本索引（**非拥有**；`instrHookSetScriptIndex` 赋值，
    //   `PluginHost` 析构时按指针比对清）。只在命中物化时 `nameOf(id)`（0 次 guest 读）。
    const ScriptIndex* script_index = nullptr;
    // 最近一次 probe 用到的 guest 内存（`clear()` / `remove()` 在没有 X86 时也能把重定向恢复）。
    GuestMemory* mem = nullptr;
    std::uint32_t next_id = 1;
    // ★ S2a：反向 sink（runtime → ui）。**不拥有** `user`；分发与通知都在本文件的锁外口径上
    //   （与 entries 同一份"无锁"事实，见施工图 §未证 1/3）。
    std::vector<InstrHookSink> sinks;
    // ★ S0（缺陷 3）：本构建注入的 `lift_instr_hook` 站点数。缺省 1 = "视作可用"
    //   （纯 runtime / 测试夹具没有 AOT 形状；只有 AOT 的初始化路径会把它改成真实值）。
    std::uint32_t injection_sites = 1;
    // ★ S2c：表里**有没有** `{opcode}` 订阅（probe 的 opcode 读闸门）。
    //   `recomputeGates()` 在 add / remove / releaseOwner / clear 之后维护；没有 opcode 订阅时
    //   probe 不必每拍多付一次 `rd32(pc)`（`Want sink` 那一次仍然只在**命中后**才付）。
    bool has_opcode_entry = false;
    // ★ Phase 1：表里有没有 `wants_dispatch=true` 的 sink（`on_dispatch` 的每拍闸门）。
    bool has_dispatch_sink = false;
    // ★ S2c-2 / scriptlet：`on_hits` 正在跑（`tick.edit.local` / `tick.scriptlet*` 的窗口）+
    //   本拍的序号与现场。`probe_serial` 每拍 +1；`hit_serial == probe_serial` ⇒ "这条 entry 本次命中"。
    //   `probe_frame` / `probe_mem` 只在 `on_hits` 期间非空。
    bool dispatching = false;
    std::uint64_t probe_serial = 0;
    Frame* probe_frame = nullptr;
    GuestMemory* probe_mem = nullptr;
    // ★ scriptlet（POC）：active 栈（后进先出；见 `ScriptletActive`）。
    std::vector<ScriptletActive> scriptlets;
};

State& state() {
    static State s;
    return s;
}

std::atomic<bool> g_active{false};

bool read32(const GuestMemory& mem, std::uint32_t ea, std::uint32_t* out) {
    if (!mem.committed(ea, 4u)) return false;
    *out = mem.rd32(ea);
    return true;
}

bool write32(GuestMemory& mem, std::uint32_t ea, std::uint32_t raw) {
    if (!mem.committed(ea, 4u)) return false;
    mem.wr32(ea, raw);
    return true;
}

/** 失败回执（静态字面量；scriptlet 的共用段用它，⛔ 让每个入口各写一份词表）。 */
bool failWith(const char** err, const char* why) {
    if (err != nullptr) *err = why;
    return false;
}

/** u32 小端落字节（与 `instrHookScriptletBuild` 的 `emit` 同一份编码口径）。 */
void putLe32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

Entry* findEntry(std::uint32_t handle) {
    for (Entry& e : state().entries) {
        if (e.id == handle) return &e;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------
// scriptlet（POC）：arena / active 栈 / 单槽入口重定向
// ---------------------------------------------------------------------------------------

/**
 * 收回 scriptlet 的入口重定向（幂等）。判据 = **CAS**：`当前值 == written`（我写进去的 delta）才写回
 * 入口原 raw。
 * 为什么必须比对：窗口 = "写入 delta" → "下一条脚本指令派发前"。那一段时间里**整条指令**都在跑
 * （shim / 读点 / 另一个 Run 回调都可能碰脚本体）。无条件写回 `raw` 会把别人的写静默抹掉；
 * 反过来若别人已经把它改成别的值，我写的 delta 已经不在那里（入口不再指向我的 arena 槽）⇒
 * 不改不欠 —— 也不存在"无限重入"（那条只在我写的 delta 还活着时才可能）。
 * 读不到（未提交）⇒ 不写：那不是"有人写过"，是"这个地址现在不可读"。
 */
void restoreRedirect() {
    State& st = state();
    if (!st.redirect.armed) return;
    st.redirect.armed = false;
    if (st.mem == nullptr) return;
    std::uint32_t current = 0;
    if (!read32(*st.mem, st.redirect.addr, &current) || current != st.redirect.written) return;
    (void)write32(*st.mem, st.redirect.addr, st.redirect.raw);
}

/** 释放**全部** active 槽（幂等；不清内存 —— 槽里的字节再也不执行）。★ 顺带收回入口重定向。 */
void scriptletReleaseAll() {
    restoreRedirect();
    state().scriptlets.clear();
}

/**
 * 派发前的 active 栈结算（★ 在**匹配插件之前**调）。
 * 返回 true = 这一拍在 scriptlet 内部（或 arena 里的孤儿 pc）⇒ probe **直接 return**，不派发任何
 * 插件 handler。
 *
 * 规则：
 *   · pc 在本层 `[start, end)` ⇒ 命中栈顶（嵌套返回父 scratch 时父层保留）；
 *   · pc 在 arena 内但不在栈顶 ⇒ 弹出/释放，**循环**直到空或落在某层；
 *   · pc 不在 arena ⇒ 只有**创建者帧自己**（`cur == frame_cur`）的层算"已离开 scratch" ⇒ 弹出；
 *     `call-script` 切到子帧时父层保留（INFOIT 跑完回到 ALCHEMY 的尾条 jmp）。
 */
bool scriptletSettle(std::uint32_t pc, std::uint32_t cur) {
    State& st = state();
    if (st.scriptlets.empty()) return false;
    const bool in_arena =
        pc >= kScriptletArenaEa && pc < kScriptletArenaEa + kScriptletArenaBytes;
    if (!in_arena) {
        while (!st.scriptlets.empty() && st.scriptlets.back().frame_cur == cur) {
            st.scriptlets.pop_back();
        }
        return false;
    }
    while (!st.scriptlets.empty()) {
        const ScriptletActive& top = st.scriptlets.back();
        if (pc >= top.start && pc < top.end) return true;
        st.scriptlets.pop_back();
    }
    // arena 里但没有 active 层能解释它：照样不派发（它不是脚本体的指令）。
    return true;
}

/** 找一个空闲槽（首次使用先提交 arena 的两页）。失败 = 8 层全占 / 提交失败。 */
bool scriptletAllocate(GuestMemory& mem, std::uint32_t* slot) {
    if (!mem.committed(kScriptletArenaEa, kScriptletArenaBytes)) {
        if (!mem.commitZeroed(kScriptletArenaEa, kScriptletArenaBytes, RegionKind::Other,
                              "scriptlet")) {
            return false;
        }
    }
    bool used[kScriptletSlotCount] = {};
    for (const ScriptletActive& a : state().scriptlets) {
        if (a.slot < kScriptletArenaEa) continue;
        const std::uint32_t off = a.slot - kScriptletArenaEa;
        if ((off % kScriptletSlotBytes) != 0) continue;
        const std::uint32_t index = off / kScriptletSlotBytes;
        if (index < kScriptletSlotCount) used[index] = true;
    }
    for (std::uint32_t i = 0; i < kScriptletSlotCount; ++i) {
        if (used[i]) continue;
        *slot = kScriptletArenaEa + i * kScriptletSlotBytes;
        return true;
    }
    return false;
}

/**
 * 两个 scriptlet 入口（`ops` / `image`）**共用**的容器校验：本拍命中的必须是
 * `0x8C jmp` / operand 1 的 type 0 / raw 可读 / body 可换算。成功 ⇒ `*resume_raw` = 入口原 raw。
 * ⛔ 两条入口各写一份（入口判据漂一处就是静默的）。
 */
bool scriptletEntryRaw(GuestMemory& mem, const Frame& f, std::uint32_t* resume_raw,
                       const char** err) {
    std::uint32_t opcode = 0;
    std::uint32_t type = 0;
    std::uint32_t raw = 0;
    if (!read32(mem, f.pc, &opcode) || opcode != 0x8Cu) return failWith(err, "bad_entry");
    if (!read32(mem, f.pc + 4, &type) || type != 0) return failWith(err, "bad_entry");
    if (!read32(mem, f.pc + 8, &raw)) return failWith(err, "bad_entry");
    if (f.body == 0 || f.pc < f.body) return failWith(err, "bad_entry");
    *resume_raw = raw;
    return true;
}

/**
 * 两个 scriptlet 入口**共用**的安装尾段（⛔ 不要各写一套执行器）：
 * 分配 arena 槽 → 写 payload（**含**尾条 `jmp resume_raw`）→ 可选写 param（裸 u32）→
 * **武装**单槽入口重定向（`ScriptletRedirect`：`pc+8` ← slot delta，probe 在 handler 之后应用）
 * → 压 active。
 *
 * `payload` / `len` = 完整字节流（调用方已把尾条接在最后）；`len ≤ kScriptletSlotBytes`。
 * `param == nullptr` 或 `present == false` ⇒ 不写 param（ops 入口就是这样）。
 * `resume_raw` = 入口原 raw（由调用方经 `scriptletEntryRaw` 读好并校验）。
 * 失败 ⇒ false + 静态字面量（`no_slot` / `bad_entry` / `bad_target`）。
 * ★ 分配先于写：`no_slot` / `bad_entry` 时 payload 一个字节都没写；槽没压进 active ⇒ 立刻可复用。
 * ★ **单槽语义**：`redirect.armed` 为真 ⇒ 本窗口**已经**有一次重定向在等应用（同一次 `on_hits`
 *   里的第二次 install）。单槽只能指向一段 payload ⇒ 后到的这次**拒绝**（`no_slot`，零副作用：
 *   不占槽、不写 payload、不压 active）。理由：接受它会静默丢掉第一次（它的 payload 再也不会被
 *   跳到），而回执 `applied=true` 就成了假读数 —— 本仓不接受静默失效。设计只给单槽，没有
 *   `too_many_slots`，所以复用已有的 `no_slot`（"没有可用的执行槽"）。
 */
bool scriptletInstall(State& st, const Frame& f, GuestMemory& mem, std::uint32_t resume_raw,
                      const std::uint8_t* payload, std::size_t len,
                      const ScriptletImageParam* param, const char** err) {
    if (st.redirect.armed) return failWith(err, "no_slot");
    std::uint32_t slot = 0;
    if (!scriptletAllocate(mem, &slot)) return failWith(err, "no_slot");
    // 入口 raw = (slot − body) >>> 2 —— body 必须可换算、slot 必须 4 字节对齐且在其后。
    if (slot <= f.body || ((slot - f.body) & 3u) != 0) return failWith(err, "bad_entry");
    const std::uint32_t delta = (slot - f.body) >> 2;
    mem.writeBytes(slot, payload, len);
    if (param != nullptr && param->present) {
        // ★ **裸 u32**（⛔ 不 ENC）：param 是 type 0 立即操作数（如 `mov (global-int …) <mapId>`）。
        //   偏移 / 长度已由调用方按 `bytes.length` 校验；这里只兜"槽不可写"（正常不可能）。
        if (!write32(mem, slot + param->offset, param->value)) return failWith(err, "bad_target");
    }
    // ★ 武装（⛔ 不在这里写 guest）：probe 在 `on_hits` **之后**应用，下一拍派发前恢复。
    st.redirect = ScriptletRedirect{true, f.pc + 8u, resume_raw, delta};
    st.scriptlets.push_back(
        ScriptletActive{slot, slot, slot + static_cast<std::uint32_t>(len), f.cur});
    if (err != nullptr) *err = nullptr;
    return true;
}

bool sampleFrame(X86& cpu, Frame* out) {
    if (cpu.mem == nullptr) return false;
    GuestMemory& mem = *cpu.mem;
    Frame f;
    if (!read32(mem, kEngineSingletonGlobal, &f.engine) || f.engine == 0) return false;
    if (!read32(mem, f.engine + kEngineCurOffset, &f.cur) || f.cur >= kFrameCount) return false;
    const std::uint32_t frame = f.engine + kFrameBase + kFrameStride * f.cur;
    if (!read32(mem, frame + kFrameBodyBaseOffset, &f.body)) return false;
    if (!read32(mem, frame + kFramePcOffset, &f.pc)) return false;
    if (!read32(mem, frame + kFrameArgOffset, &f.id)) return false;
    if (!read32(mem, frame + kLocalIntCount, &f.int_count)) return false;
    if (!read32(mem, frame + kLocalIntBase, &f.int_base)) return false;
    if (!read32(mem, frame + kLocalPtrCount, &f.ptr_count)) return false;
    if (!read32(mem, frame + kLocalPtrBase, &f.ptr_base)) return false;
    f.has_key = read32(mem, f.engine + kCodecKeyOffset, &f.key);
    // ★ scriptlet：这里**不再**拒 `pc` 落在脚本体之外 —— scratch 里的 pc 也要能结算 active 栈
    //   （`pos` 只在 body 内有效时才填；调用方先 settle，再按这一条判"这一拍要不要派发"）。
    if (f.body != 0 && f.pc >= f.body && (f.pc - f.body) <= kMaxScriptBodyBytes) {
        f.pos = kLocalScriptHeaderLen + (f.pc - f.body);
    } else {
        f.pos = 0;  // 0 不是合法 pos（`pos_zero` 在注册时被拒）⇒ 不会被 `{script,pos}` 命中
    }
    *out = f;
    return true;
}

/** `id → 名字`（只在某条 hook 首次命中时做一次；之后按 id 比）。 */
bool resolveScriptName(X86& cpu, std::uint32_t id, std::string* out) {
    if (cpu.mem == nullptr) return false;
    MarkerSampler sampler;
    MarkerSample sample = sampler.sampleIdentity(*cpu.mem);
    if (!sample.valid || sample.id != id) return false;
    sampler.resolveName(*cpu.mem, &sample);
    if (sample.name_degraded || sample.name.empty()) return false;
    *out = sample.name;
    return true;
}

/**
 * ★ S2c：`Frame` 的名字缓存（一次派发**最多**解析一次）。
 * 为什么需要：`{script}` / `{opcode}` 形态（以及首次命中前的 `{script,pos}`）都要按名字判定；
 * 而 `sampleIdentity` + `resolveName` 是十几次 guest 读 —— 多条订阅同拍命中时不能各付一次。
 * 命中缓存（`script_id`）之后只比 id，连这一次都不付。
 */
bool frameName(X86& cpu, Frame* f) {
    if (f->name_tried) return f->name_ok;
    f->name_tried = true;
    std::string out;
    f->name_ok = resolveScriptName(cpu, f->id, &out);
    if (f->name_ok) f->name = std::move(out);
    return f->name_ok;
}

/**
 * ★ S2c：一条 Entry 是否命中这一拍。`f` **非 const**：名字缓存要写回 `Frame`。
 * ① form 的**零读**判据先走；② `{opcode}` 才判 opcode（读不到 ⇒ 不命中，⛔ 不编 0）；
 * ③ 身份：`script_id != kNoScriptId` ⇒ **只比整数**（Phase 2a 起登记期就解析好；`0` 是合法根 id）；
 *   `script_id == kNoScriptId` 且 `script` 非空 ⇒ 旧的按名字解析（只可能出现在
 *   `gate.index_untrusted` 的慢路径 —— 快路径的条目都有 id）。
 * ★ 四种 form 在 S2c-1 一次写全（纯判定、零额外成本，C++ 用例直接驱动）；**JS 面只放开点 / opcode**。
 * ★ ⛔ 本函数**不写** `e.script_id`（没有"首次命中缓存 id"）：门是按 id 建的，probe 里改 id 会让
 *   门 / 条目分叉（旧实现靠写回省一次名字解析，Phase 2b 起只保留 `Frame` 级缓存）。
 */
bool matchEntry(X86& cpu, Frame& f, const Entry& e) {
    switch (e.form) {
        case InstrHookForm::Pos:
            if (f.pos != e.pos) return false;
            break;
        case InstrHookForm::Range:
            if (f.pos < e.lo || f.pos >= e.hi) return false;
            break;
        case InstrHookForm::Script:
            break;  // 没有 pos 判据（整本脚本每一拍都命中）
        case InstrHookForm::Opcode:
            break;  // 交给 ②
    }
    if (e.form == InstrHookForm::Opcode) {
        if (!f.opcode_ok) return false;
        if (f.opcode != e.opcode) return false;
    }
    if (e.script_id != kNoScriptId) {
        if (e.script_id != f.id) return false;
    } else if (!e.script.empty()) {
        if (!frameName(cpu, &f)) return false;
        if (f.name != e.script) return false;
    }
    return true;
}

/** 维护 `State::has_opcode_entry`（O(n)，n = 订阅数个位数）。add / remove / releaseOwner / clear 之后调。 */
void recomputeGates() {
    State& st = state();
    bool opcode = false;
    for (const Entry& e : st.entries) {
        if (e.form == InstrHookForm::Opcode) {
            opcode = true;
            break;
        }
    }
    st.has_opcode_entry = opcode;
    bool dispatch = false;
    for (const InstrHookSink& sink : st.sinks) {
        if (sink.wants_dispatch && sink.on_dispatch != nullptr) {
            dispatch = true;
            break;
        }
    }
    st.has_dispatch_sink = dispatch;
}

/**
 * ★ Phase 2b（设计 §3.4 / §7.1）：**整表重建门**。
 * 调用点 = `instrHookAddEx` 尾部 / `instrHookRemove`（表改完、`notifyReleased` 之前）/
 * `instrHookReleaseOwner`（erase 之后、notify 之前）/ `instrHookClear`（clear 之后）。
 * ⛔ `instrHookAddSink` / `instrHookRemoveSink` 不碰门（sink 不参与匹配）。
 *
 * 顺序与落位（⛔ 不增量、不保留旧值）：
 *   1. 清 `slots` / `hash_` / 全局掩码；按 Entry **首次出现顺序**给每个不同的 script_id 分配槽；
 *   2. `hash_` 容量 = 下一个 ≥ `2·n_slots` 的 2 的幂（n_slots = 0 ⇒ 两张表都空）；
 *   3. 每条 Entry 按 form 落位：`{opcode}` → 全局掩码；`{script,opcode}` → 槽掩码；
 *      `{script,pos}` → `points`；`{script,lo,hi}` → `ranges`；`{script}` → `any_pos`；
 *   4. 每槽 `points` 按 pos、`ranges` 按 lo 排序；⛔ 不做区间合并 / `kMaxIntervals` / `pos_always`。
 *
 * **保守退路**（⛔ 不许静默漏命中）：name-only（`script_id == kNoScriptId`）/
 * `opcode ≥ 1024`（1024 位放不下）/ 哈希插入探测超上限 ⇒ `gate.index_untrusted = true`。
 */
void rebuildGate() {
    State& st = state();
    InstrGate& g = st.gate;
    g.index_untrusted = false;
    g.global_has_opcode = false;
    std::memset(g.opmask_global, 0, sizeof g.opmask_global);
    g.slots.clear();
    g.hash_.clear();
    g.n_slots = 0;
    g.hash_mask = 0;

    // ---- ① 分配槽（Entry 首次出现顺序）----
    for (const Entry& e : st.entries) {
        if (e.script.empty()) continue;  // 只有 `{opcode}`（无 script）会走到这里；没有槽
        if (e.script_id == kNoScriptId) {
            g.index_untrusted = true;  // name-only：门无法按 id 建 ⇒ 整条 run 走慢路径
            continue;
        }
        if (gateSlotOfBuild(g, e.script_id) < 0) {
            BinSlot slot;
            slot.script_id = e.script_id;
            g.slots.push_back(std::move(slot));
            g.n_slots = static_cast<std::uint32_t>(g.slots.size());
        }
    }
    if (g.n_slots != 0) {
        std::uint32_t cap = 1;
        while (cap < 2u * g.n_slots) cap <<= 1u;
        g.hash_mask = cap - 1u;
        g.hash_.assign(cap, 0u);
        for (std::uint32_t i = 0; i < g.n_slots; ++i) {
            std::uint32_t h = (g.slots[i].script_id * 2654435761u) & g.hash_mask;
            std::uint32_t probes = 0;
            while (g.hash_[h] != 0) {
                h = (h + 1u) & g.hash_mask;
                if (++probes >= kGateProbeLimit) {
                    // 插入就要 4 步 ⇒ 查表（上限 3）会漏。保守退到慢路径（正确但变慢），打一次。
                    g.index_untrusted = true;
                    warnGateProbeOnce();
                }
            }
            g.hash_[h] = i + 1u;
        }
    }

    // ---- ② 按 form 落位 ----
    for (const Entry& e : st.entries) {
        switch (e.form) {
            case InstrHookForm::Opcode: {
                if (e.opcode >= kOpmaskBits) {
                    // 1024 位放不下：⛔ 不许静默截断（那会让 `{opcode: 0x1c1}` 永不命中）⇒ 慢路径。
                    g.index_untrusted = true;
                    continue;
                }
                if (e.script.empty()) {
                    g.global_has_opcode = true;
                    opmaskSet(g.opmask_global, e.opcode);
                    continue;
                }
                if (e.script_id == kNoScriptId) {
                    g.index_untrusted = true;
                    continue;
                }
                const int index = gateSlotOfBuild(g, e.script_id);
                if (index < 0) {
                    g.index_untrusted = true;  // 建表逻辑坏了（①已建槽）；保守
                    continue;
                }
                BinSlot& b = g.slots[static_cast<std::size_t>(index)];
                b.has_opcode = true;
                opmaskSet(b.opmask, e.opcode);
                continue;
            }
            case InstrHookForm::Script: {
                if (e.script_id == kNoScriptId) {
                    g.index_untrusted = true;
                    continue;
                }
                const int index = gateSlotOfBuild(g, e.script_id);
                if (index < 0) {
                    g.index_untrusted = true;
                    continue;
                }
                g.slots[static_cast<std::size_t>(index)].any_pos = true;
                continue;
            }
            case InstrHookForm::Pos:
            case InstrHookForm::Range: {
                if (e.script_id == kNoScriptId) {
                    g.index_untrusted = true;
                    continue;
                }
                const int index = gateSlotOfBuild(g, e.script_id);
                if (index < 0) {
                    g.index_untrusted = true;
                    continue;
                }
                BinSlot& b = g.slots[static_cast<std::size_t>(index)];
                if (e.form == InstrHookForm::Pos) {
                    b.points.push_back(GatePoint{e.pos, e.id});
                } else {
                    b.ranges.push_back(GateTempRange{e.lo, e.hi, e.id});
                }
                continue;
            }
            default:
                g.index_untrusted = true;
                continue;
        }
    }

    // ---- ③ 排序（n_bin < 10；⛔ 不合并）----
    for (BinSlot& b : g.slots) {
        std::sort(b.points.begin(), b.points.end(),
                  [](const GatePoint& x, const GatePoint& y) { return x.pos < y.pos; });
        std::sort(b.ranges.begin(), b.ranges.end(),
                  [](const GateTempRange& x, const GateTempRange& y) { return x.lo < y.lo; });
    }

    // `has_opcode_entry` / `has_dispatch_sink` 仍是**慢路径**的闸门（`probeSlowPath` 用前者，
    // 每拍 `on_dispatch` 用后者）；快路径只读门。⛔ 不要把它挪走（`plugin/at-where-opcode` 的
    // 慢路径判据在 `plugin-runtime` 夹具上就靠它）。
    recomputeGates();
}

void captureLocals(const GuestMemory& mem, const Frame& f, Entry* e) {
    e->last_ints.clear();
    e->last_ptrs.clear();
    e->last_targets.clear();
    for (const std::uint32_t n : e->cap_ints) {
        std::uint32_t raw = 0;
        if (n >= f.int_count || !read32(mem, f.int_base + 4 * n, &raw)) {
            e->last_ints.push_back(0u);
            continue;
        }
        e->last_ints.push_back(f.has_key ? decodeInt(raw, f.key) : raw);
    }
    for (const std::uint32_t n : e->cap_ptrs) {
        std::uint32_t p = 0;
        std::uint32_t v = 0;
        const bool have_p = n < f.ptr_count && read32(mem, f.ptr_base + 4 * n, &p);
        e->last_ptrs.push_back(have_p ? p : 0u);
        if (have_p && p != 0 && read32(mem, p, &v) && f.has_key) v = decodeInt(v, f.key);
        e->last_targets.push_back(have_p && p != 0 ? v : 0u);
    }
}

/**
 * ★ Phase 1：求值 `cap_ops` 个操作数（`sub_41BF50` 的 case 集；见头文件的口径）。
 *   指令布局：`[u32 opcode][u32 type][u32 raw] × argc`；第 i 个（0 基）的 type 在 `pc+4+8i`。
 *   ⛔ 解析失败只清 `last_ops_ok` 的那一位，不编 0（读方必须看位）。
 */
bool evalOperand(const GuestMemory& mem, const Frame& f, std::uint32_t index, std::uint32_t* out) {
    std::uint32_t type = 0;
    std::uint32_t raw = 0;
    if (!read32(mem, f.pc + 4u + 8u * index, &type)) return false;
    if (!read32(mem, f.pc + 8u + 8u * index, &raw)) return false;
    switch (type) {
        case 0:  // 立即数（int）
        case 1:  // float 立即数（IEEE 位型）
            *out = raw;
            return true;
        case 3: {  // global-int（DEC）
            std::uint32_t base = 0;
            std::uint32_t count = 0;
            std::uint32_t key = 0;
            if (!read32(mem, f.engine + kGlobalIntBase, &base) || base == 0) return false;
            if (!read32(mem, f.engine + kGlobalIntCount, &count)) return false;
            if (raw >= count) return false;
            std::uint32_t v = 0;
            if (!read32(mem, base + 4u * raw, &v)) return false;
            if (!read32(mem, f.engine + kCodecKeyOffset, &key)) return false;
            *out = decodeInt(v, key);
            return true;
        }
        case 4: {  // global-float（裸位型）
            std::uint32_t base = 0;
            std::uint32_t count = 0;
            if (!read32(mem, f.engine + 0x0005D808u, &base) || base == 0) return false;
            if (!read32(mem, f.engine + 0x0005D7ECu, &count)) return false;
            if (raw >= count) return false;
            return read32(mem, base + 4u * raw, out);
        }
        case 9: {  // local-int（DEC）
            if (raw >= f.int_count) return false;
            std::uint32_t v = 0;
            if (!read32(mem, f.int_base + 4u * raw, &v)) return false;
            *out = f.has_key ? decodeInt(v, f.key) : v;
            return true;
        }
        case 0xA: {  // local-float（裸位型）
            if (raw >= f.int_count) return false;
            return read32(mem, f.int_base + 4u * raw, out);
        }
        case 0xC: {  // local-ptr（**解引用**后 DEC）
            if (raw >= f.ptr_count) return false;
            std::uint32_t p = 0;
            if (!read32(mem, f.ptr_base + 4u * raw, &p) || p == 0) return false;
            std::uint32_t v = 0;
            if (!read32(mem, p, &v)) return false;
            *out = f.has_key ? decodeInt(v, f.key) : v;
            return true;
        }
        case 0xD: {  // local-float-ptr（解引用后裸位型）
            if (raw >= f.ptr_count) return false;
            std::uint32_t p = 0;
            if (!read32(mem, f.ptr_base + 4u * raw, &p) || p == 0) return false;
            return read32(mem, p, out);
        }
        default:
            return false;  // 字符串 / 未覆盖的类型：⛔ 不猜
    }
}

void captureOperands(const GuestMemory& mem, const Frame& f, Entry* e) {
    const std::uint32_t n = e->cap_ops < 16u ? e->cap_ops : 16u;
    e->last_ops.assign(n, 0u);
    e->last_ops_ok = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t v = 0;
        if (evalOperand(mem, f, i, &v)) {
            e->last_ops[i] = v;
            e->last_ops_ok |= (1u << i);
        }
    }
}

/**
 * ★ S2a：条目被摘掉时逐条通知 sink（ui 层据此释放对应的 JS handler）。
 * 调用纪律：**必须在 `erase` / `remove_if` / `clear` 之后**调（⛔ 不要在谓词里调 ——
 * sink 会跑 JS，JS 一旦能改表就会让遍历中的容器失效）；`id` 由调用方先存成局部值。
 */
void notifyReleased(std::uint32_t handle) {
    for (const InstrHookSink& s : state().sinks) {
        if (s.on_released != nullptr) s.on_released(s.user, handle);
    }
}

}  // namespace

bool instrHooksActive() { return g_active.load(std::memory_order_relaxed); }

void instrHookAddSink(const InstrHookSink& sink) {
    State& st = state();
    // 同一个 `user` 幂等（重复注册 = 替换）：保证"实例重建后不会留下两条同 user 的 sink"。
    for (InstrHookSink& s : st.sinks) {
        if (s.user == sink.user) {
            s = sink;
            recomputeGates();
            if (s.wants_dispatch && s.on_dispatch != nullptr) g_active.store(true, std::memory_order_relaxed);
            return;
        }
    }
    st.sinks.push_back(sink);
    recomputeGates();
    // ★ 只有 dispatch sink（没有 hook 条目）也必须让 probe 跑起来（否则 `on_dispatch` 永远不触发）。
    if (sink.wants_dispatch && sink.on_dispatch != nullptr) g_active.store(true, std::memory_order_relaxed);
}

void instrHookRemoveSink(void* user) {
    State& st = state();
    st.sinks.erase(std::remove_if(st.sinks.begin(), st.sinks.end(),
                                  [user](const InstrHookSink& s) { return s.user == user; }),
                   st.sinks.end());
    recomputeGates();
    if (st.entries.empty() && !st.has_dispatch_sink) g_active.store(false, std::memory_order_relaxed);
}

bool instrHookHasSink() { return !state().sinks.empty(); }

std::uint32_t instrHookAddEx(std::uint64_t owner, const InstrHookWhere& where, InstrHookKind kind,
                             const char** err) {
    auto fail = [err](const char* why) {
        if (err != nullptr) *err = why;
        return 0u;
    };
    // ★ S0（缺陷 3）：注入面不存在 ⇒ **当场拒绝**（⛔ 不返回一个永远 hits=0 的句柄）。
    if (state().injection_sites == 0) return fail("no_injection");
    // 形状校验：`form` 决定哪几个字段有意义（⛔ 不做"模糊推断"）。
    switch (where.form) {
        case InstrHookForm::Pos:
            if (where.script.empty()) return fail("script_empty");
            if (where.pos == 0) return fail("pos_zero");
            break;
        case InstrHookForm::Range:
            if (where.script.empty()) return fail("script_empty");
            if (where.lo >= where.hi) return fail("range_empty");
            break;
        case InstrHookForm::Script:
            // ★ 整本脚本：`script` 空 = "所有脚本的每一拍"，那是**没有过滤**的全局订阅 —— 不是
            //   一个可用的形状（S2c 的 JS 面也不开放）⇒ 与 `{}` 同一条 `bad_where`。
            if (where.script.empty()) return fail("bad_where");
            break;
        case InstrHookForm::Opcode:
            break;  // opcode 可带可选 script（`{script, opcode}`）
        default:
            return fail("bad_where");
    }
    Entry entry;
    entry.id = state().next_id++;
    entry.owner = owner;
    entry.hook_kind = kind;
    entry.form = where.form;
    entry.script = where.script;
    // ★ Phase 2a：登记期解析出来的脚本 id（0 = 没解析 ⇒ 旧的名字匹配路径）。
    entry.script_id = where.script_id;
    entry.pos = where.form == InstrHookForm::Pos ? where.pos : 0u;
    entry.lo = where.lo;
    entry.hi = where.hi;
    entry.opcode = where.opcode;
    state().entries.push_back(std::move(entry));
    g_active.store(true, std::memory_order_relaxed);
    // ★ Phase 2b：编辑点整表重建门（§7.1）。AddEx 是"表改完"⇒ 这里重建，probe 下一条指令就能用。
    rebuildGate();
    if (err != nullptr) *err = nullptr;
    return state().entries.back().id;
}

bool instrHookEditLocal(std::uint32_t index, std::uint32_t value, const char** err) {
    auto fail = [err](const char* why) {
        if (err != nullptr) *err = why;
        return false;
    };
    // ★ 窗口 = `on_hits` 里（"当前帧"只在那时存在；与 `tick.scriptlet*` 同一份现场）。
    State& st = state();
    if (!st.dispatching || st.probe_frame == nullptr || st.probe_mem == nullptr) return fail("not_hit");
    const Frame& f = *st.probe_frame;
    // ★ 判据顺序 = 先目标、后 key、最后写（与头文件列的回执词表同序）。越界 ⇒ 连 key 都不看，
    //   因为"这个槽不存在"比"编不了码"更根本。
    if (index >= f.int_count) return fail("bad_target");
    if (!f.has_key) return fail("no_key");
    const std::uint32_t addr = f.int_base + 4 * index;
    // ★ **持久写**：`encodeInt` → `write32`，写完就结束（本模块不再有"下一拍恢复"的账）。
    if (!write32(*st.probe_mem, addr, encodeInt(value, f.key))) return fail("bad_target");
    if (err != nullptr) *err = nullptr;
    return true;
}

bool instrHookScriptletBuild(const ScriptletOp* ops, std::size_t count, std::uint32_t resume_raw,
                             std::uint8_t* out, std::size_t cap, std::size_t* len, const char** err) {
    auto fail = [err](const char* why) {
        if (err != nullptr) *err = why;
        return false;
    };
    if (out == nullptr) return fail("null_out");
    if (count > kScriptletMaxOps) return fail("too_many_ops");
    if (count != 0 && ops == nullptr) return fail("null_ops");
    std::size_t used = 0;
    const auto emit = [&](std::uint32_t value) {
        if (used + 4 > cap) return false;
        out[used++] = static_cast<std::uint8_t>(value & 0xFFu);
        out[used++] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
        out[used++] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
        out[used++] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
        return true;
    };
    for (std::size_t i = 0; i < count; ++i) {
        const ScriptletOp& op = ops[i];
        switch (op.kind) {
            case ScriptletOpKind::MovGlobal:
                // `mov (global-int id) value` = 0x55 / type 3 / raw id / type 0 / raw value
                if (!emit(0x55u) || !emit(3u) || !emit(op.id) || !emit(0u) || !emit(op.value)) {
                    return fail("out_full");
                }
                break;
            case ScriptletOpKind::MovLocal:
                // `mov (local-int id) value` = 0x55 / type **9** / raw id / type 0 / raw value
                // ★ 与 MovGlobal 同构，**只有 operand 1 的 type 不同**（9 = local-int、3 = global-int）。
                //   ★ 为什么是 9 而不是 1：type 1 是 **float** 立即数（`age-format` 的 `getTypeLabel`
                //   / `getType` 表）；语料里 `mov (local-int …)` 的 operand 1 type 逐字节就是 9
                //   （ALCHEMY.BIN 0x64 = `55 09 … 35 1A 01 00 00 … 06`；INFOIT.BIN 0x24E0 =
                //   `55 09 … 4C A4 … 0`）。编成 1 会被引擎当 float ⇒ local 一个字节都不写（静默不生效）。
                //   `id` 的帧内上界（`id < int_count`）不在这里判 —— 编码器拿不到帧，
                //   由 `instrHookScriptlet` 在写 guest 之前按现场帧校验。
                if (!emit(0x55u) || !emit(9u) || !emit(op.id) || !emit(0u) || !emit(op.value)) {
                    return fail("out_full");
                }
                break;
            case ScriptletOpKind::CallScript:
                // `call-script id` = 0x03 / type 0 / raw id
                if (!emit(0x03u) || !emit(0u) || !emit(op.id)) return fail("out_full");
                break;
            case ScriptletOpKind::CallGuest: {
                // `call pos` = 0x8F / type 0 / raw = (pos − 0x3C) >>> 2（与 `jmp` 的 raw 同坐标）。
                // ★ 这里只做"位置空间"的校验（编码器拿不到 body）：pos ≥ 0x3C、偏移 < 16 MiB、
                //   4 字节对齐（位置是 dword 下标；不对齐会被 `>>> 2` 静默截断）。
                //   body / arena 相关的目标校验在 `instrHookScriptlet` 里（写 guest 之前）。
                if (op.pos < kLocalScriptHeaderLen) return fail("bad_target");
                const std::uint32_t offset = op.pos - kLocalScriptHeaderLen;
                if (offset >= kMaxScriptBodyBytes || (offset & 3u) != 0) return fail("bad_target");
                if (!emit(0x8Fu) || !emit(0u) || !emit(offset >> 2)) return fail("out_full");
                break;
            }
            default:
                return fail("bad_op");
        }
    }
    // 尾条：`jmp <入口那条 jmp 的原 raw>` —— 引擎自己把 PC 设回去（len 清 0，推进块加 0）。
    if (!emit(0x8Cu) || !emit(0u) || !emit(resume_raw)) return fail("out_full");
    if (len != nullptr) *len = used;
    if (err != nullptr) *err = nullptr;
    return true;
}

bool instrHookScriptlet(std::uint32_t handle, const ScriptletOp* ops, std::size_t count,
                        const char** err) {
    auto fail = [err](const char* why) {
        if (err != nullptr) *err = why;
        return false;
    };
    Entry* e = findEntry(handle);
    if (e == nullptr) return fail("no_such_hook");
    if (e->hook_kind == InstrHookKind::Once) return fail("once_tick");
    State& st = state();
    if (!st.dispatching || st.probe_frame == nullptr || st.probe_mem == nullptr) return fail("not_hit");
    if (e->hit_serial != st.probe_serial) return fail("not_hit");
    Frame& f = *st.probe_frame;
    GuestMemory& mem = *st.probe_mem;

    // 入口必须是 `0x8C jmp`，且操作数 1 的 type == 0（v1 只认这一种容器）。
    // ★ 与 `instrHookScriptletImage` 共用同一份校验（`scriptletEntryRaw`）。
    std::uint32_t resume_raw = 0;
    if (!scriptletEntryRaw(mem, f, &resume_raw, err)) return false;

    // 先编码（⛔ 不先占槽：编码失败不该消耗 slot）。
    std::uint8_t payload[kScriptletSlotBytes];
    std::size_t len = 0;
    if (!instrHookScriptletBuild(ops, count, resume_raw, payload, sizeof payload, &len, err)) {
        return false;
    }
    // ★ `callGuest` 的 **body 相关**校验（编码器拿不到 body）：目标必须在**当前脚本体**
    //   `[body, body+0x01000000)` 内、且不能落在 scriptlet arena。位置空间（pos ≥ 0x3C / 16 MiB /
    //   对齐）已由 build 保证。⛔ 仍在写 guest / 占槽之前 ⇒ 失败不消耗 slot、不写一个字节。
    for (std::size_t i = 0; i < count; ++i) {
        if (ops[i].kind != ScriptletOpKind::CallGuest) continue;
        const std::uint32_t target = f.body + (ops[i].pos - kLocalScriptHeaderLen);
        if (target < f.body) return fail("bad_target");  // u32 回绕（body + offset 越界）
        if (target >= kScriptletArenaEa && target < kScriptletArenaEa + kScriptletArenaBytes) {
            return fail("bad_target");
        }
    }
    // ★ `movLocal` 的 **帧相关**校验（编码器拿不到帧）：`id` 是当前帧的 int local **槽号** ⇒
    //   必须 `< 帧的 int_count`（与 `instrHookEditLocal` 的同一个地址判据）。
    //   ⛔ 在写 guest / 占槽之前 —— 越界 ⇒ `bad_target`，不写一个字节、不消耗 slot（否则会写进
    //   相邻 local / 池外，静默坏）。
    for (std::size_t i = 0; i < count; ++i) {
        if (ops[i].kind != ScriptletOpKind::MovLocal) continue;
        if (ops[i].id >= f.int_count) return fail("bad_target");
    }
    // 安装尾段（分配 / 写 payload / 武装入口重定向 / 压 active）与镜像入口共用。
    return scriptletInstall(st, f, mem, resume_raw, payload, len, nullptr, err);
}

bool instrHookScriptletImage(std::uint32_t handle, const std::uint8_t* bytes, std::size_t len,
                             const ScriptletImageParam& param, const char** err) {
    Entry* e = findEntry(handle);
    if (e == nullptr) return failWith(err, "no_such_hook");
    if (e->hook_kind == InstrHookKind::Once) return failWith(err, "once_tick");
    State& st = state();
    if (!st.dispatching || st.probe_frame == nullptr || st.probe_mem == nullptr) {
        return failWith(err, "not_hit");
    }
    if (e->hit_serial != st.probe_serial) return failWith(err, "not_hit");
    Frame& f = *st.probe_frame;
    GuestMemory& mem = *st.probe_mem;

    // 入口容器与 ops 入口同一份判据（`0x8C jmp` / type 0 / raw / body）。
    std::uint32_t resume_raw = 0;
    if (!scriptletEntryRaw(mem, f, &resume_raw, err)) return false;

    // ★ 先判长度再碰指针：4 的倍数 + 尾条 12 B 必须落进一个槽（0x200）。
    //   超长 / 未对齐 ⇒ `bad_bytes`（⛔ 一个字节都不写、不占槽）。
    if (len > kScriptletImageMaxBytes) return failWith(err, "bad_bytes");
    if ((len & 3u) != 0) return failWith(err, "bad_bytes");
    if (len != 0 && bytes == nullptr) return failWith(err, "bad_bytes");
    // param：给了 `paramValue` 却没给 `paramOffset` / 未 4 字节对齐 / 4 字节落在镜像之外。
    //   ★ 判据按 `bytes.length`（镜像本体），⛔ 不按槽大小 —— param 是镜像内的立即数。
    if (param.malformed) return failWith(err, "bad_param");
    if (param.present &&
        ((param.offset & 3u) != 0 || param.offset > len || len - param.offset < 4u)) {
        return failWith(err, "bad_param");
    }

    // payload = 镜像本体 + 宿主追加的尾条 `8C / 0 / 入口原 raw`（12 B）。
    // ★ 镜像里**不含**尾条（构建期把它留给宿主，因为 resume_raw 只有运行期才知道）。
    std::uint8_t payload[kScriptletSlotBytes];
    if (len != 0) std::memcpy(payload, bytes, len);
    putLe32(payload + len, 0x8Cu);
    putLe32(payload + len + 4u, 0u);
    putLe32(payload + len + 8u, resume_raw);
    const std::size_t total = len + kScriptletTrailerBytes;
    return scriptletInstall(st, f, mem, resume_raw, payload, total, &param, err);
}

std::size_t instrHookScriptletActiveDepth() { return state().scriptlets.size(); }

bool instrHookSetCapture(std::uint32_t handle, const std::vector<std::uint32_t>& ints,
                         const std::vector<std::uint32_t>& ptrs) {
    Entry* e = findEntry(handle);
    if (e == nullptr) return false;
    e->cap_ints.assign(ints.begin(), ints.begin() + static_cast<std::ptrdiff_t>(ints.size() < 8 ? ints.size() : 8));
    e->cap_ptrs.assign(ptrs.begin(), ptrs.begin() + static_cast<std::ptrdiff_t>(ptrs.size() < 8 ? ptrs.size() : 8));
    return true;
}

bool instrHookSetOperandCapture(std::uint32_t handle, std::uint32_t count) {
    Entry* e = findEntry(handle);
    if (e == nullptr) return false;
    e->cap_ops = count > 16u ? 16u : count;
    e->last_ops.clear();
    e->last_ops_ok = 0;
    return true;
}

bool instrHookStats(std::uint32_t handle, InstrHookStatus* out) {
    const Entry* e = findEntry(handle);
    if (e == nullptr) return false;
    InstrHookStatus s;
    s.id = e->id;
    s.script = e->script;
    s.pos = e->pos;
    s.hook_kind = e->hook_kind;
    s.form = e->form;
    s.lo = e->lo;
    s.hi = e->hi;
    s.opcode = e->opcode;
    s.hits = e->hits;
    s.last_id = e->last_id;
    s.last_ints = e->last_ints;
    s.last_ptrs = e->last_ptrs;
    s.last_ptr_targets = e->last_targets;
    s.last_ops = e->last_ops;
    s.last_ops_ok = e->last_ops_ok;
    *out = std::move(s);
    return true;
}

bool instrHookRemove(std::uint32_t handle) {
    State& st = state();
    for (auto it = st.entries.begin(); it != st.entries.end(); ++it) {
        if (it->id == handle) {
            st.entries.erase(it);
            if (st.entries.empty()) {
                g_active.store(false, std::memory_order_relaxed);
                // ★ scriptlet：没有 hook 了 ⇒ active 栈 + 入口重定向一起收（否则槽永远占着、
                //   入口 jmp 还指着 arena）。
                scriptletReleaseAll();
            }
            // ★ Phase 2b（§7.1）：表改完、`notifyReleased` 之前整表重建门。
            rebuildGate();
            // ★ S2a：**摘完再通知** —— sink 会跑 JS，JS 在 S2c 之后可能改表 ⇒ 不能让它在
            //   遍历 / 谓词里被调（见 `notifyReleased` 的调用纪律）。
            notifyReleased(handle);
            return true;
        }
    }
    return false;
}

void instrHookReleaseOwner(std::uint64_t owner) {
    State& st = state();
    // ★ scriptlet：Run 收口 = 释放全部 active 槽并收回入口重定向（幂等；槽里的字节再也不执行）。
    scriptletReleaseAll();
    // ① 先收集本 owner 的 id（撤表之前；之后 `findEntry` 就查不到了）。
    std::vector<std::uint32_t> released;
    for (const Entry& e : st.entries) {
        if (e.owner == owner) released.push_back(e.id);
    }
    // ② 撤掉本 owner 的全部 hook（别的 owner 原样）。
    // ★ S2a：先把要摘的 id 收集到局部（⛔ 不在 `remove_if` 的谓词里调 sink）；
    //   摘完之后逐条 `notifyReleased` ⇒ ui 释放对应的 JS handler。
    st.entries.erase(std::remove_if(st.entries.begin(), st.entries.end(),
                                    [owner](const Entry& e) { return e.owner == owner; }),
                     st.entries.end());
    if (st.entries.empty()) g_active.store(false, std::memory_order_relaxed);
    // ★ Phase 2b（§7.1）：erase 之后、notify 之前整表重建门。
    rebuildGate();
    for (const std::uint32_t id : released) notifyReleased(id);
}

void instrHookClear() {
    // ★ scriptlet：清表 = 释放全部 active 槽 + 收回入口重定向（幂等）。
    scriptletReleaseAll();
    State& st = state();
    // ★ S2a：同上 —— 先存 id、再 `clear`、最后逐条通知（sink 会跑 JS，⛔ 不在清表过程中调）。
    std::vector<std::uint32_t> released;
    released.reserve(st.entries.size());
    for (const Entry& e : st.entries) released.push_back(e.id);
    st.entries.clear();
    g_active.store(false, std::memory_order_relaxed);
    // ★ Phase 2b（§7.1）：clear 之后整表重建门（结果 = 空门）。
    rebuildGate();
    for (const std::uint32_t id : released) notifyReleased(id);
}

void instrHookSetInjectionSites(std::uint32_t n) { state().injection_sites = n; }

// ★ Phase 2b（§3.1 / §6.2）：启动期脚本索引只赋值（⛔ 不 rebuild 门 —— 门按 Entry 的 script_id 建，
//   与"id → 名字"是两个方向）。
//   ⚠ 没有索引 **不等于** 慢路径（复审 C · F4）：门只看 `Entry::script_id`；索引指针只服务命中物化的
//   `h.script` 名字。⇒ 没有索引但条目有 id 时**仍走快路径**，只是 `nameOf` 不可用、退回
//   `frameName`（guest 名字解析）。真正触发 `gate.index_untrusted` 的是**条目没有 id**
//   （`script_id == kNoScriptId`），而那通常正是"索引不可用 ⇒ 登记期解析不出 id"的结果 ——
//   两者相关但**不是同一件事**（例如夹具直接给 id 但没有索引）。
void instrHookSetScriptIndex(const ScriptIndex* index) { state().script_index = index; }

// ★ 只在**当前指针等于传入指针**时清：`plugin-runtime` 会反复建 / 拆 `PluginHost`，旧 host 的析构
//   ⛔ 不许把新 host 刚设的索引清掉（那会让快路径静默退化成慢路径 / 名字物化走 guest 读）。
void instrHookClearScriptIndex(const ScriptIndex* index) {
    State& st = state();
    if (st.script_index != index) return;
    st.script_index = nullptr;
}

std::vector<InstrHookStatus> instrHookList() {
    std::vector<InstrHookStatus> out;
    out.reserve(state().entries.size());
    for (const Entry& e : state().entries) {
        InstrHookStatus s;
        s.id = e.id;
        s.script = e.script;
        s.pos = e.pos;
        s.hook_kind = e.hook_kind;
        s.form = e.form;
        s.lo = e.lo;
        s.hi = e.hi;
        s.opcode = e.opcode;
        s.hits = e.hits;
        s.last_id = e.last_id;
        s.last_ints = e.last_ints;
        s.last_ptrs = e.last_ptrs;
        s.last_ptr_targets = e.last_targets;
        s.last_ops = e.last_ops;
        s.last_ops_ok = e.last_ops_ok;
        out.push_back(std::move(s));
    }
    return out;
}

// =====================================================================================
// ★ Phase 2b（§6.3 / §7.3）：**慢路径** = 唯一退路（`gate.index_untrusted`）
//
// 这是 Phase 2b-A 删完 `tick.patch` 之后的 probe **原样搬过来**（17 段里的 ①–⑰ 除 patch 段），
// 只做 §13 的两处裁决：
//   ① 删开头的 `g_active` 读（§13.1：只在 `lift_instr_hook` 判一次）；
//   ② `cpu.mem == nullptr` 的判空改成前置条件 + `assert`（§13.2）。
// 触发条件（保守，⛔ 不允许"装上了但永不命中"）：
//   · Entry 是 name-only（`script_id == kNoScriptId`：没有 VFS 的纯夹具 / 索引不可用）；
//   · `{opcode}` 的 opcode ≥ 1024（1024 位掩码放不下）；
//   · 门的哈希插入探测超上限（建表异常）。
// ★ 它**自己**恢复 scriptlet 重定向 / 采样 / 名字匹配 —— 快路径⛔ 不要先恢复一遍再进来（会付两次）。
// =====================================================================================
namespace {

void probeSlowPath(X86& cpu) {
    // ☆ 前置条件（§13.2）：调用方已保证 `cpu.mem != nullptr`（`instrHookProbe` 的 assert）。
    assert(cpu.mem != nullptr);
    State& st = state();
    st.mem = cpu.mem;

    // ① 先收回上一拍的 scriptlet 入口重定向（窗口 = 一条脚本指令；单槽，见 `ScriptletRedirect`）。
    restoreRedirect();

    Frame f;
    if (!sampleFrame(cpu, &f)) return;
    // ★ scriptlet：active 栈在**匹配插件之前**结算 —— 命中 scratch 直接 return（scriptlet 内部
    //   对外不可见）；pc 回到脚本体 ⇒ 弹出创建者帧的那一层（子帧执行时保留父层）。
    if (scriptletSettle(f.pc, f.cur)) return;
    // pos 只在脚本体里有效（0 = 非法）。scratch 的 pc 已经在上面被 scriptlet 吃掉；
    // 走到这里还越界 ⇒ 不是任何脚本指令，⛔ 不派发（尤其不让 `{script}` 形态误命中）。
    if (f.body == 0 || f.pc < f.body || (f.pc - f.body) > kMaxScriptBodyBytes) return;
    // ★ Phase 1：每条脚本指令派发前一次（没有命中也会调）—— 关"绑定 opcode 的纹理创建窗口"。
    //   位置在**匹配之前**：上一条指令的 handler 已经返回，窗口在这里结算最精确。
    if (st.has_dispatch_sink) {
        for (const InstrHookSink& sink : st.sinks) {
            if (sink.wants_dispatch && sink.on_dispatch != nullptr) sink.on_dispatch(sink.user);
        }
    }
    // 本拍序号：`hit_serial == probe_serial` ⇒ "这条 entry 本拍命中"（`tick.scriptlet*` 的判据）。
    st.probe_serial += 1;

    // ★ S2a：有 sink 才收集命中 id（遍历中不改表：sink 会跑 JS，分发挪到循环结束之后）。
    const bool want_sink = instrHookHasSink();
    // ★ S2c：opcode 读闸门 —— 慢路径保留 `has_opcode_entry`（`recomputeGates` 维护）：
    //   存在 `{opcode}` 订阅才每拍多付一次 `rd32(pc)`（快路径不再用它，见 `rebuildGate`）。
    if (st.has_opcode_entry) f.opcode_ok = read32(*cpu.mem, f.pc, &f.opcode);

    std::uint32_t hit_ids[8];
    std::size_t n_hits = 0;
    std::vector<std::uint32_t> hit_overflow;  // 只在 >8 命中时才分配（S2c 起可达：同点多条）

    for (Entry& e : st.entries) {
        // ★ S2c：四种 form 的统一判定（名字匹配只在这条退路上发生 —— 条目没有 script id）。
        if (!matchEntry(cpu, f, e)) continue;
        // ★ Phase 2b：⛔ 不再把 `f.id` 写回 `e.script_id`（门按 id 建；写回会让门 / 状态分叉）。

        e.hits += 1;
        e.last_id = f.id;
        e.hit_serial = st.probe_serial;  // ★ S2c-2：本拍命中（`tick.scriptlet*` 的 `not_hit` 判据）
        // ★★ S2a：记命中 id 必须在**这里**（`e.hits += 1` 之后、任何 `continue` 之前）。
        if (want_sink) {
            if (n_hits < 8) {
                hit_ids[n_hits++] = e.id;
            } else {
                hit_overflow.push_back(e.id);
            }
        }
        if (!e.cap_ints.empty() || !e.cap_ptrs.empty()) captureLocals(*cpu.mem, f, &e);
        if (e.cap_ops != 0) captureOperands(*cpu.mem, f, &e);
    }
    if (!want_sink || (n_hits == 0 && hit_overflow.empty())) return;

    // ★ 命中之后才付的两次读：
    //   ① opcode（`InstrHit::opcode`；`{opcode}` 订阅已经读过就复用）—— 读不到 ⇒ 缺键，⛔ 不编 0；
    //   ② 本次派发的脚本名（`Tick.now.script`）—— `{script,pos}` 命中缓存之后 `matchEntry` 只比 id，
    //      `Frame::name` 可能还没解析；这里补一次（`Frame` 缓存 ⇒ 每拍最多一次）。
    if (!f.opcode_ok) f.opcode_ok = read32(*cpu.mem, f.pc, &f.opcode);
    if (!f.name_ok) (void)frameName(cpu, &f);

    // ★ ④ 物化 InstrHit（**遍历之后**：此时没有任何 `Entry&` 活着；后续 handler 可以安全改表）。
    const std::size_t total = n_hits + hit_overflow.size();
    InstrHit small[8];
    std::vector<InstrHit> big;
    if (total > 8) big.resize(total);  // 只在 > 8 命中时才分配
    InstrHit* hits = total > 8 ? big.data() : small;
    std::size_t n = 0;
    const auto fill = [&](std::uint32_t id) {
        // 重新查（S2a 的原写法）：遍历之后表可能已被别的东西改过。
        Entry* e = findEntry(id);
        if (e == nullptr) return;
        InstrHit& h = hits[n++];
        h.handle = e->id;
        h.script_id = f.id;
        h.script = f.name_ok ? f.name.c_str() : "";  // ★ 这次派发的脚本名（见 InstrHit 头注）
        h.pos = f.pos;
        h.opcode = f.opcode;
        h.opcode_ok = f.opcode_ok;
        h.hits = e->hits;
        h.int_base = f.int_base;
        h.int_count = f.int_count;
        h.ptr_base = f.ptr_base;
        h.ptr_count = f.ptr_count;
        h.codec_key = f.key;
        h.codec_ok = f.has_key;
    };
    for (std::size_t i = 0; i < n_hits; ++i) fill(hit_ids[i]);
    for (const std::uint32_t id : hit_overflow) fill(id);
    if (n == 0) return;
    // ★ ⑤ 一次派发**一次** `on_hits`（注册序 = `hits[0..n)`）—— 链需要"这批就是全部"这个事实。
    st.dispatching = true;
    st.probe_frame = &f;
    st.probe_mem = cpu.mem;
    for (const InstrHookSink& s : st.sinks) {
        if (s.on_hits != nullptr) s.on_hits(s.user, hits, n);
    }
    st.dispatching = false;
    st.probe_frame = nullptr;
    st.probe_mem = nullptr;

    // ★ ⑥ 应用本拍 handler 里**武装**的那一次 scriptlet 入口重定向（单槽；下一拍 probe 开头按 CAS 收回）。
    if (st.redirect.armed) {
        (void)write32(*cpu.mem, st.redirect.addr, st.redirect.written);
    }
}

}  // namespace

void instrHookProbe(X86& cpu) {
    // ☆ 前置条件（§7.2 / §13.2）：**只在主线程**调用（`lift_instr_hook` 已保证 `!cpu.audio_feeder`）；
    //   `cpu.mem != nullptr` 由入口 / 夹具保证。两者都用 assert 钉住，⛔ 热路径不再判空。
    assert(!cpu.audio_feeder);
    assert(cpu.mem != nullptr);
    State& st = state();
    GuestMemory& mem = *cpu.mem;
    st.mem = &mem;

    // ② 唯一退路（§6.3 / §7.3）：索引不可信 ⇒ 旧全量 probe（⛔ 不要先恢复一遍再进去）。
    if (st.gate.index_untrusted) {
        probeSlowPath(cpu);
        return;
    }
    const InstrGate& g = st.gate;  // ★ L0（§7.2）：只在主线程读写，**无原子 / 无锁**

    // ④ scriptlet 的单槽入口重定向：只有它 arm 着时才有事做（0 读）。
    if (st.redirect.armed) restoreRedirect();

    // ⑧' 空门且**没有** scriptlet / dispatch sink ⇒ 0 读直接返回（§2.2 首行 / §13.3.6）。
    //     ★ 这两条非空条件不能省：`scriptletSettle` / `on_dispatch` 即使在门空时也必须跑。
    if (g.n_slots == 0 && !g.global_has_opcode && st.scriptlets.empty() && !st.has_dispatch_sink) {
        return;
    }

    // ⑤ 定位帧：3 读里的前 2 个（`engine` / `cur`）。
    std::uint32_t engine = 0, cur = 0;
    if (!read32(mem, lift::kEngineSingletonGlobal, &engine) || engine == 0) return;
    if (!read32(mem, engine + lift::kEngineCurOffset, &cur) || cur >= lift::kFrameCount) return;
    const std::uint32_t frame = engine + lift::kFrameBase + lift::kFrameStride * cur;

    std::uint32_t body = 0, pc = 0, id = 0;
    bool id_read = false;                 // `id` 已读（全局 `{opcode}` 的口子会延到命中之后）
    bool have_pc = false;                 // pc 是否已读（opcode 分支只需要它）
    bool have_bp = false;                 // body/pc 是否都已读
    bool in_body = false;                 // 原 `body == 0 || pc < body || pc-body > 16 MiB` 判据
    const auto loadPc = [&]() -> bool {   // 1 读
        if (have_pc) return true;
        if (!read32(mem, frame + lift::kFramePcOffset, &pc)) return false;
        have_pc = true;
        return true;
    };
    const auto loadBodyPc = [&]() -> bool {  // 最多 2 读（顺序与 `sampleFrame` 相同：body 先、pc 后）
        if (have_bp) return true;
        if (!read32(mem, frame + lift::kFrameBodyBaseOffset, &body)) return false;
        if (!loadPc()) return false;
        have_bp = true;
        in_body = body != 0 && pc >= body && (pc - body) <= kMaxScriptBodyBytes;
        return true;
    };

    // ⑥ scriptlet active 栈：非空才需要 pc（`scriptletSettle` 只读 pc / cur）；判据与慢路径逐字相同。
    if (!st.scriptlets.empty()) {
        if (!loadPc()) return;
        if (scriptletSettle(pc, cur)) return;  // scratch 内部（或 arena 孤儿）⇒ 对外不可见
    }

    // ⑦ dispatch sink：**每一条**脚本指令一次（今天也在 body/pc 门之后、匹配之前）。
    if (st.has_dispatch_sink) {
        if (!loadBodyPc()) return;
        if (!in_body) return;
        for (const InstrHookSink& s : st.sinks) {
            if (s.wants_dispatch && s.on_dispatch != nullptr) s.on_dispatch(s.user);
        }
    }

    // ⑧ 门的静态空判（此刻 scriptlet / sink 已经处理完 ⇒ 可以安全返回）。
    const bool want_opcode_global = g.global_has_opcode;
    if (g.n_slots == 0 && !want_opcode_global) return;

    // ⑨ BIN 门：只有存在槽时才需要 id（全局 `{opcode}` 用不到它）。
    if (g.n_slots != 0) {
        if (!read32(mem, frame + kFrameArgOffset, &id)) return;
        id_read = true;
    }
    // ★ 1 次哈希查找（≤3 探测），不是全 id 空间的稠密映射。
    const int slot_index = (g.n_slots != 0) ? gateSlotOf(g, id) : -1;
    const BinSlot* b = (slot_index >= 0) ? &g.slots[static_cast<std::size_t>(slot_index)] : nullptr;

    // ⑩ 没有槽、也没有全局 opcode ⇒ ★ 3 读快路径到此结束。
    if (b == nullptr && !want_opcode_global) return;

    // ⑪ pos 门：只有"这个槽有 pos 条件"才需要 body/pc。
    bool pass = false;
    const bool slot_has_pos = (b != nullptr) && (b->any_pos || !b->points.empty() || !b->ranges.empty());
    if (slot_has_pos) {
        if (!loadBodyPc()) return;
        if (!in_body) return;  // pos 只在脚本体里有意义（与慢路径同一条门）
        const std::uint32_t pos_now = kLocalScriptHeaderLen + (pc - body);
        if (b->any_pos) {
            pass = true;  // `{script}` 恒真（`InstrHookForm::Script` 保留，见 §11-3）
        } else {
            // 点集：**线性扫描**（≤ n_bin 次比较，n_bin < 10；实现只选这一种，⛔ 不要两套）。
            for (const GatePoint& p : b->points) {
                if (p.pos == pos_now) {
                    pass = true;
                    break;
                }
            }
            // 临时 range（`once` / `waitAny`；典型 0–1 条，命中即撤）。
            if (!pass) {
                for (const GateTempRange& r : b->ranges) {
                    if (pos_now >= r.lo && pos_now < r.hi) {
                        pass = true;
                        break;
                    }
                }
            }
        }
    }

    // ⑫ opcode 门：**只有**本槽关心 opcode 或全局关心 opcode 时才付 `rd32(pc)`。
    std::uint32_t opcode = 0;
    bool opcode_ok = false;
    const bool slot_has_opcode = (b != nullptr) && b->has_opcode;
    if (!pass && (slot_has_opcode || want_opcode_global)) {
        if (!loadPc()) return;                 // 1 读（pos 分支已读过 ⇒ 0 读）
        opcode_ok = read32(mem, pc, &opcode);  // 1 读（读不到 ⇒ opcode 条目不命中，⛔ 不编 0）
        if (opcode_ok) {
            if (slot_has_opcode) pass = opmaskTest(b->opmask, opcode);
            if (!pass && want_opcode_global) pass = opmaskTest(g.opmask_global, opcode);
        }
        if (pass) {  // ★ 放行前必须过 body/pc 门（与慢路径同一条）
            if (!loadBodyPc()) return;
            if (!in_body) return;
        }
    }
    if (!pass) return;
    if (!have_bp) return;  // 构造上到不了（三条放行路径都过了 body/pc 门）

    // ⑬ 门通过（⇒ 至少一条 Entry 会命中）：
    //    · 只剩全局 `{opcode}` 时 id 还没读 —— 物化要 `script_id` / 名字，命中才付这 1 读；
    //    · **必须补读 opcode**：本槽 / 全局有 opcode 条目时，`matchEntry` 的 Opcode 分支要求
    //      `f.opcode_ok`；pos 命中而没读的话，同一拍里另一条 `{script,opcode}` 会被静默丢掉。
    if (!id_read) {
        if (!read32(mem, frame + kFrameArgOffset, &id)) return;
    }
    if (!opcode_ok && (slot_has_opcode || want_opcode_global)) {
        opcode_ok = read32(mem, pc, &opcode);
    }
    const std::uint32_t pos = kLocalScriptHeaderLen + (pc - body);  // 此刻 in_body 已成立

    st.probe_serial += 1;
    Frame f;
    f.engine = engine;
    f.cur = cur;
    f.body = body;
    f.pc = pc;
    f.id = id;
    f.pos = pos;
    f.opcode = opcode;
    f.opcode_ok = opcode_ok;  // 已读的复用，⛔ 不重读
    if (!read32(mem, frame + kLocalIntCount, &f.int_count)) return;
    if (!read32(mem, frame + kLocalIntBase, &f.int_base)) return;
    if (!read32(mem, frame + kLocalPtrCount, &f.ptr_count)) return;
    if (!read32(mem, frame + kLocalPtrBase, &f.ptr_base)) return;
    f.has_key = read32(mem, engine + kCodecKeyOffset, &f.key);

    // ⑭ 既有条目循环（`matchEntry` 逐字不变）+ 命中记账 + capture；名字分支在快路径**不可达**
    //    （没有 id 的条目会让 `rebuildGate` 把整条 run 标成 `index_untrusted` ⇒ 走慢路径）。
    const bool want_sink = instrHookHasSink();
    std::uint32_t hit_ids[8];
    std::size_t n_hits = 0;
    std::vector<std::uint32_t> hit_overflow;  // 只在 >8 命中时才分配（同点多条）
    for (Entry& e : st.entries) {
        if (!matchEntry(cpu, f, e)) continue;
        // ★ ⛔ 不写回 `e.script_id`（门 / 条目会分叉；`Frame` 级缓存已经够）。
        e.hits += 1;
        e.last_id = f.id;
        e.hit_serial = st.probe_serial;  // ★ `tick.scriptlet*` 的 `not_hit` 判据
        // ★★ S2a：记命中 id 必须在**这里**（`e.hits += 1` 之后、任何 `continue` 之前）。
        if (want_sink) {
            if (n_hits < 8) {
                hit_ids[n_hits++] = e.id;
            } else {
                hit_overflow.push_back(e.id);
            }
        }
        if (!e.cap_ints.empty() || !e.cap_ptrs.empty()) captureLocals(mem, f, &e);
        if (e.cap_ops != 0) captureOperands(mem, f, &e);
    }
    if (!want_sink || (n_hits == 0 && hit_overflow.empty())) return;

    // ⑮ 命中之后才付：opcode（`InstrHit::opcode` / `Tick.now.opcode`；`{opcode}` / `{script,opcode}`
    //    订阅已经读过就复用）—— 读不到 ⇒ 缺键，⛔ 不编 0。
    if (!f.opcode_ok) f.opcode_ok = read32(mem, f.pc, &f.opcode);

    // ⑯ 物化 InstrHit（**遍历之后**：此时没有任何 `Entry&` 活着；handler 可以安全改表）。
    //    `script` 优先取启动索引（0 次 guest 读、进程级生命周期）；没有索引 / 没名字才退回
    //    `Frame::name`（慢路径的旧行为；`Frame` 级缓存 ⇒ 每拍最多一次）。
    const std::size_t total = n_hits + hit_overflow.size();
    InstrHit small[8];
    std::vector<InstrHit> big;
    if (total > 8) big.resize(total);  // 只在 > 8 命中时才分配
    InstrHit* hits = total > 8 ? big.data() : small;
    std::size_t n = 0;
    const auto fill = [&](std::uint32_t handle) {
        // 重新查（S2a 的原写法）：遍历之后表可能已被别的东西改过（handler 还没跑，但链路靠它）。
        Entry* e = findEntry(handle);
        if (e == nullptr) return;
        const char* script_name = nullptr;
        if (st.script_index != nullptr) script_name = st.script_index->nameOf(f.id);
        if (script_name == nullptr) {
            (void)frameName(cpu, &f);
            script_name = f.name_ok ? f.name.c_str() : "";
        }
        InstrHit& h = hits[n++];
        h.handle = e->id;
        h.script_id = f.id;
        h.script = script_name;
        h.pos = f.pos;
        h.opcode = f.opcode;
        h.opcode_ok = f.opcode_ok;
        h.hits = e->hits;
        h.int_base = f.int_base;
        h.int_count = f.int_count;
        h.ptr_base = f.ptr_base;
        h.ptr_count = f.ptr_count;
        h.codec_key = f.key;
        h.codec_ok = f.has_key;
    };
    for (std::size_t i = 0; i < n_hits; ++i) fill(hit_ids[i]);
    for (const std::uint32_t handle : hit_overflow) fill(handle);
    if (n == 0) return;
    // ★ ⑰ 一次派发**一次** `on_hits`（注册序 = `hits[0..n)`）；期间 `dispatching` / `probe_frame`
    //    有效 ⇒ handler 里的 `tick.edit.local` / `tick.scriptlet*` 能用这块现场。
    st.dispatching = true;
    st.probe_frame = &f;
    st.probe_mem = &mem;
    for (const InstrHookSink& s : st.sinks) {
        if (s.on_hits != nullptr) s.on_hits(s.user, hits, n);
    }
    st.dispatching = false;
    st.probe_frame = nullptr;
    st.probe_mem = nullptr;

    // ★ ⑱ 应用本拍 handler 里**武装**的那一次 scriptlet 入口重定向（单槽；下一拍 probe 开头按 CAS 收回）。
    //   时序 = handler **之后**（handler 必须看到入口原 raw 的读数）。它不挂在某条订阅的账上；
    //   唯一的例外是**表被清空**（`ctx.off(自己)` 撤掉最后一条 / `hook.clear`）：那会走
    //   `scriptletReleaseAll` → `restoreRedirect` ⇒ 本拍不再落地（入口还是原 raw ⇒ CAS 不写 ⇒ 0 字节）。
    if (st.redirect.armed) {
        (void)write32(mem, st.redirect.addr, st.redirect.written);
    }
}

}  // namespace lift

// ★ AOT 在 3 个脚本派发点注入的入口（`aot/aot_hook_ea.h` 的 `kScriptDispatchEas`）。
//   缺省只读一个 atomic<bool>；⛔ 不要挪进 `lift_dyn`（那会让每次间接跳转都付费）。
extern "C" void lift_instr_hook(void* cpu_ptr) {
    // ★ 2026-12-10（§13.2）：AOT 注入点恒传 `%cpu` ⇒ 纯指针判空降级为 assert（⛔ 不再 return 兜）。
    assert(cpu_ptr != nullptr);
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ★ `--age-profile`（缺省关）：独立闸门，**不**要求装 hook（`instrHooksActive()` 是插件面）。
    //   先取时（区间归给上一条指令），再做 probe：probe 自己的成本算进下一条的区间。
    if (lift::ageInsnProfileActive()) lift::ageInsnProfileTick(cpu);
    // ★ 2026-12-10（§7.2）：插件是纯游戏业务、**不感知其它线程** ⇒ 音频 feeder 一律不进插件面。
    //   ⛔ 这不是"支持 feeder 并发"，是**前置条件**（probe 的 assert 钉住；release 违反 = UB）。
    if (cpu.audio_feeder) return;
    // ★ 2026-12-10（§13.1）：`g_active` **只在入口判一次**（probe 里那处已删）。
    if (!lift::instrHooksActive()) return;
    lift::instrHookProbe(cpu);
}

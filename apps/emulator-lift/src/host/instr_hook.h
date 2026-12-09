// emulator-lift · **脚本指令位置钩子**（插件面能力；正式实现）
//
// 三种能力是**彼此独立**的（用户裁决 2026-11-26 晚：触发 ≠ 修改）：
//   ① **触发**：`ctx.at` / `ctx.once` 装一条"到点"的观察 —— 只计数，⛔ 不做任何写；
//   ② **读**：`tick.local.{int,ptr,ptrDword}` 在**命中那一拍**按需读 local；
//   ③ **改**：`tick.patch(target, value)` 在**这条指令读之前**覆盖一个 dword，
//      下一条脚本指令派发前逐字节恢复 ⇒ **净变化 0**（⛔ 不是持久写；持久写是 `tick.edit`）。
//   ⇒ 插件可以只触发不读、只读不改、或装好触发后再决定改什么（`patch` 可反复覆盖/撤回）。
//
// 入口（谁在什么时刻调本模块）：VM 的脚本派发是 3 个 `call eax/edx`（`aot/aot_hook_ea.h` 的
//   `kScriptDispatchEas`），生成器在这 3 个站点注入 `call void @lift_instr_hook(ptr %cpu)`
//   ⇒ **每条脚本指令执行前**宿主都能看一眼"现在要执行的是哪个脚本的哪个位置"。
//   ⛔ 不要在 `lift_dyn` 里用 `[esp]` 回溯返回地址判定：那会让每次间接跳转（≈54.8k/帧）都付费，
//   而且"我是谁"靠猜。
//
// 三条纪律：
//   · **缺省零成本**：一条 hook 都没装时 `lift_instr_hook` 只读一个 latched atomic<bool>；
//   · **判据只有 (脚本身份, pos)**：⛔ 没有"按 EA 特判"；
//   · **恢复是义务**：覆盖前保存 raw（含 ENC 编码位），下一次任一派发先恢复；`clear()` / Run 收口也恢复。
//
// 位置坐标：`pos = 0x3C + (pc − 脚本体基址)` —— 与 `dist/views/data/*.txt` 的 `label_%08x` 同坐标。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lift {

struct X86;

/** 覆盖目标。
 *  ★ `LocalPtrInt` 的 `index` = **指针 local 下标**（如 `local-ptr 2`）⇒ patch 它**指向**的那个 dword
 *    （⛔ **不是**指针槽本身；`{localInt}` / `{globalInt}` 才是 patch 槽本身）。
 *  ★ `value` 对 `LocalPtrInt` / `LocalInt` / `GlobalInt` 是**语义值**（写回时按引擎 key 做 ENC）；
 *    对 `ScriptArg` 是**裸 raw**（⛔ 不过 ENC —— 操作数 type 必须 0，见 `targetAddressIn`）。
 */
enum class InstrPatchKind : std::uint8_t {
    LocalPtrInt = 0,  // `index` = 指针 local 下标 ⇒ 改 `local-ptr index` **指向**的 dword（int 语义：ENC/DEC）
    LocalInt = 1,     // `index` = int local 下标（`local-int N`）
    GlobalInt = 2,    // `index` = 全局池 id（`global-int N`；与 `ctx.edit.global.set` 同一个 id 空间）
    // ★ scriptlet（POC）：`index` = **操作数序号 1..N**（第 1 个操作数 raw 在 `PC+8`）。
    //   `value` 是**裸 raw**（⛔ 不过 ENC）。
    ScriptArg = 3,
};

const char* instrPatchKindName(InstrPatchKind kind);

// ---- 订阅形状（S2c）----
// ★ 为什么 form 是枚举而不是"一个 pos + lo/hi 的联合"：`Pos` 的 `pos` 语义必须逐字保留
//   （`InstrHookStatus.pos` 与 `matchEntry` 都读它；Range 的 `pos` 保持 0）。
enum class InstrHookForm : std::uint8_t {
    Pos = 0,     // {script, pos}
    Range = 1,   // {script, lo, hi} —— [lo, hi)
    Script = 2,  // {script}（整本脚本，每一拍都命中）
    Opcode = 3,  // {opcode} / {script, opcode}
};

inline const char* instrHookFormName(InstrHookForm form) {
    switch (form) {
        case InstrHookForm::Pos:
            return "pos";
        case InstrHookForm::Range:
            return "range";
        case InstrHookForm::Script:
            return "script";
        case InstrHookForm::Opcode:
            return "opcode";
    }
    return "?";
}

// ★ 两种**用途**（决定链参与 / Run 存活），⛔ 不要合并成 bool：
//   Sub  = `ctx.at`（参与链、算 hasPendingWork；同点多条允许）
//   Once = `ctx.once` 的临时 hook（被动、算 hasPendingWork；同点多条允许）
enum class InstrHookKind : std::uint8_t { Sub = 0, Once = 1 };

inline const char* instrHookKindName(InstrHookKind kind) {
    switch (kind) {
        case InstrHookKind::Sub:
            return "sub";
        case InstrHookKind::Once:
            return "once";
    }
    return "?";
}

/** 一条订阅的匹配条件。`form` 决定哪一个字段有效；`script` 空 = 不按脚本过滤（只允许 Opcode）。 */
struct InstrHookWhere {
    InstrHookForm form = InstrHookForm::Pos;
    std::string script;
    // ★ Phase 2a（REQ-01M9DWBT2FWCK0917TF2TX0Y83）：**登记期**从启动索引解析出来的统一文件 id
    //   （规则见 `core/script_index.h`：根 = 文件表下标，区 = `(zone<<24)|下标`）。
    //   `0` = 还没解析（**兼容**：C++ 夹具 / 没有 VFS 的纯测试仍按名字匹配；⚠ 根 id 0 =
    //   `SYSTEM4.BIN` 合法，那一格退回名字匹配，结果仍正确、只是不走整数快路径）。
    //   ⛔ 不要在 `matchEntry` 里再按名字反查 id —— 那是 Phase 2b 的门的事。
    std::uint32_t script_id = 0;
    std::uint32_t pos = 0;     // Pos
    std::uint32_t lo = 0;      // Range
    std::uint32_t hi = 0;      // Range
    std::uint32_t opcode = 0;  // Opcode（form == Opcode 时总参与）
};

/** `Tick.local.*` 的三类读（与 `InstrPatchKind` 同一族概念：都是"local 的哪一格"）。 */
enum class InstrLocalKind : std::uint8_t { Int = 0, Ptr = 1, PtrDword = 2 };

/** 一次命中现场里 local 的**取址视图**（由 `InstrHit` 的散字段装配；值本身按需读）。
 *  ★ 为什么带 `has_key`：语义值 = DEC(raw, key)（`value_codec.h`）；没有 key 就不能声称是语义值。 */
struct InstrLocalView {
    std::uint32_t int_base = 0;
    std::uint32_t int_count = 0;
    std::uint32_t ptr_base = 0;
    std::uint32_t ptr_count = 0;
    std::uint32_t codec_key = 0;
    bool has_key = false;
};

struct InstrHookStatus {
    std::uint32_t id = 0;                 // 句柄（`ctx.at` 返回的那个）
    std::string script;
    std::uint32_t pos = 0;
    // ★ S2c 的观测面：用例要能判"装进去的是什么形状"（`hook.list()`），否则只能判 hits。
    //   ⛔ 复用不了 `kind`（下面那个是 **patch** 的种类，v1 语义）；这两个是新字段。
    //   `form != Pos` 时 `pos` 保持 0（form 决定哪个字段有意义，pos==0 不是错）。
    InstrHookKind hook_kind = InstrHookKind::Sub;
    InstrHookForm form = InstrHookForm::Pos;
    std::uint32_t lo = 0;
    std::uint32_t hi = 0;
    std::uint32_t opcode = 0;
    bool patch = false;                   // 这条 hook 现在**是否**装了覆盖
    InstrPatchKind kind = InstrPatchKind::LocalPtrInt;
    std::uint32_t index = 0;
    std::uint32_t value = 0;
    std::uint32_t max_hits = 0;           // 0 = 不限
    std::uint64_t hits = 0;
    std::uint64_t restores = 0;           // 已经恢复过多少次（每次覆盖之后 +1）
    // ★ S0（缺陷 2）：恢复时**当前值已经不是我们写进去的那个** ⇒ 不写回、只记这一笔。
    //   语义：窗口里有人写过同一地址（引擎自己的 guest 写 / 另一条执行流）⇒ **别人的写赢**，
    //   ⛔ 不把过期的 raw 盖回去。★ 宿主侧的**持久写**（`ctx.edit` / 控制层 `global-set`）不走这一笔：
    //   它在写的那一刻就把 pending 撤销了（见 `instrHookCancelPendingAt`）—— 那是"持久写赢"，
    //   不是"冲突"。
    std::uint64_t restore_conflicts = 0;
    std::uint64_t skips = 0;              // 到点了但没能写（目标不可读 / 没 key / 超过 maxHits）
    std::uint32_t last_id = 0;            // 最近命中的脚本文件 id
    std::vector<std::uint32_t> last_ints;       // `capture({ints})` 的语义值（最近一次命中）
    std::vector<std::uint32_t> last_ptrs;       // `capture({ptrs})` 的指针值
    std::vector<std::uint32_t> last_ptr_targets;// 上面每个指针指向的 dword（语义值；不可读 = 0）
    // ★ Phase 1 渲染元素：`instrHookSetOperandCapture` 的求值结果（第 i 个操作数 = `last_ops[i]`）。
    //   `last_ops_ok` 的 bit i = 第 i 个操作数**解析成功**（⛔ 失败不编 0 —— 读方必须看这一位）。
    std::vector<std::uint32_t> last_ops;
    std::uint32_t last_ops_ok = 0;
};

/**
 * 一次命中现场的**只读值视图**（S2a 的反向 sink：指令点命中 → ui 层 JS 回调）。
 * ★ 为什么是值而不是 `X86&` / `GuestMemory*`：
 *   ① 方向是 `src/runtime` → `src/ui`；把可变 guest 句柄交出去 = 在 `EditSink` 之外开出**第二条
 *      guest 写路径**（合同 §6 行 5/22 的口径）；
 *   ② probe 由 AOT 注入的 `extern "C" lift_instr_hook` 调 ⇒ 传引用要担心生命周期，传纯值不会悬垂；
 *   ③ `Tick.local`（S3）要的是"按需读"的**能力**，不是 `X86&`。
 * ★ `int_base/int_count/ptr_base/ptr_count/codec_key` 是 S2a **不消费**的字段：它们已经在
 *   `sampleFrame` 的 10 次读里付过钱了，留给 S3 的 `Tick.local` / capture 的按需读。
 */
struct InstrHit {
    std::uint32_t handle = 0;       // 命中的 hook 句柄（== InstrHookStatus::id）
    std::uint32_t script_id = 0;    // 本次命中的脚本文件 id（frame+0x3C）
    // ★ S2c：`script` 的语义从"订阅注册名"收紧成"**本次派发的脚本名**"（`Frame::name`）——
    //   `{opcode}` / `{script}` 形态的注册名可能是空串或与当前脚本无关，而 `Tick.now.script`
    //   必须说"这一拍在哪"。两者在 `{script,pos}` 下构造上相等（只有名字相等才会命中）⇒ v1 无感。
    //   生命周期 = **本次 `on_hits` 调用**（指向 probe 局部的 `Frame::name`）；消费者要拷贝。
    const char* script = nullptr;
    std::uint32_t pos = 0;          // label 坐标 = 0x3C + (pc − body)
    std::uint32_t opcode = 0;       // PC 上的 opcode（`mem.rd32(pc)`）
    bool opcode_ok = false;         // false ⇒ 读不到（⛔ 不编 0；JS 侧缺键）
    std::uint64_t hits = 0;         // **本次命中之后**的累计命中（== `stats().hits`）
    // ---- local 的取址视图（`Tick.local` 的按需读；S2a 只有值、没有读者）----
    std::uint32_t int_base = 0;
    std::uint32_t int_count = 0;
    std::uint32_t ptr_base = 0;
    std::uint32_t ptr_count = 0;
    std::uint32_t codec_key = 0;
    // ★ S2c：= `Frame::has_key`（`local.*` 没有 key ⇒ undefined）。与 `opcode_ok` 同一条诚实口径。
    bool codec_ok = false;
};

/**
 * 反向通道（runtime → ui）。★ 签名里**一个 JS 类型都没有**：`quickjs.h` 只许出现在
 * `ui/quickjs_value.h`（守卫 `tools/test/core-shape.test.mjs`）⇒ runtime 只能给函数指针。
 * · `on_hits`：一次**派发**一次调用，`hits[0..count)` 按**注册序**（= entries 顺序 = handle 升序），
 *   `count >= 1`。★ 为什么是批量而不是逐条：`ctx.at` 的链要"这批命中的全部、且这就是最后一条"这个
 *   事实；逐条回调下 ui 无法知道批次边界（要么加 begin/end 两个钩子 = 两套口径）。
 *   回调里改 hook 表是**允许**的（分发在 entries 遍历之后，且 hits 已经物化成值）⇒ 之后 `ctx.off` /
 *   `hook.clear` 都安全；`hits[i].script` 的生命周期 = **本次 `on_hits` 调用**。
 * · `on_released`：条目被 **remove / releaseOwner / clear** 摘掉时逐条调（ui 释放自己那份 JS 值）。
 */
struct InstrHookSink {
    void* user = nullptr;
    void (*on_hits)(void* user, const InstrHit* hits, std::size_t count) = nullptr;
    void (*on_released)(void* user, std::uint32_t handle) = nullptr;
    // ★ Phase 1：**每条脚本指令派发前**一次（没有命中也会调）。只有 `wants_dispatch=true` 的 sink
    //   才付费（`State::has_dispatch_sink` 闸门）。用途 = 关闭"绑定 opcode 的纹理创建窗口"。
    //   ⛔ 回调里不许跑 JS / 改 guest（只做宿主簿记）；与 `on_hits` 同一条单线程纪律。
    void (*on_dispatch)(void* user) = nullptr;
    bool wants_dispatch = false;
};

/**
 * 注册 / 注销。同一个 `user` 幂等（重复注册 = 替换）；
 * 多个 sink 全部收事件（生产 1 个；测试夹具可能同时活 2 个 `Impl`）。
 * ★ `instrHookAddSink` 不做线程同步：与 hook 表同一口径（S0 的 U2 未解，见施工图 §未证）。
 * ★ 生命周期：ui 层在实例创建后注册、`shutdown` **第一行**注销（之后任何 probe / release
 *   都不许回调进一个正在拆的 Impl）。
 */
void instrHookAddSink(const InstrHookSink& sink);
void instrHookRemoveSink(void* user);
/** 热路径闸门：probe 只在"有 sink"时才收集命中 id（避免每次命中都 push 一个临时 vector）。 */
bool instrHookHasSink();

/**
 * 装一条**任意形状**的订阅。`owner` = 本条订阅的归属（一个 `PluginHost` 传 `kOwner`）。
 * 失败 ⇒ 0 + `*err` 静态字面量：
 *   `script_empty` / `pos_zero` / `range_empty` / `bad_where` / `no_injection`。
 * ★ 每条订阅 = 一条 Entry（各自 handle、同一个 owner）；同点多条**允许**（v2 的链 / 多 handler）。
 */
std::uint32_t instrHookAddEx(std::uint64_t owner, const InstrHookWhere& where, InstrHookKind kind,
                             const char** err);

/**
 * ③ 改：给句柄装 / 换 / 撤覆盖。`value` = **语义值**（`LocalPtrInt` / `LocalInt` / `GlobalInt`）或
 * **裸 raw**（`ScriptArg`）；`maxHits` = 0 表示不限（只在前 N 次命中写）。
 * 传 `enabled=false` ⇒ 撤掉覆盖（hook 仍在，继续计数）。失败 ⇒ false + `*err`（`no_such_hook` / `bad_target`）。
 */
bool instrHookSetPatch(std::uint32_t handle, bool enabled, InstrPatchKind kind, std::uint32_t index,
                       std::uint32_t value, std::uint32_t max_hits, const char** err);

/** ② 读：给句柄设采样清单（最多 8 个 int / 8 个 ptr；空表 = 不采样）。 */
bool instrHookSetCapture(std::uint32_t handle, const std::vector<std::uint32_t>& ints,
                         const std::vector<std::uint32_t>& ptrs);

/**
 * ★ Phase 1：给句柄设"**求值 N 个操作数**"（最多 16；0 = 关）。命中时写
 * `InstrHookStatus::last_ops` / `last_ops_ok`。
 *
 * 求值规则 = 引擎的操作数取值 `sub_41BF50`（EA `0x41BF50`）在本设计用到的 case：
 *   type 0 立即数（raw）· 1 float 立即数（IEEE 位型）· 3 `global-int`（DEC）· 4 `global-float`（裸位型）·
 *   9 `local-int`（DEC）· 0xA `local-float`（裸位型）· 0xC `local-ptr`（**解引用**后 DEC）·
 *   0xD `local-float-ptr`（解引用后裸位型）；其它（字符串 / 未覆盖）⇒ 该位清 0。
 * ★ 指令布局：`[u32 opcode][u32 type][u32 raw] × argc`；第 i 个（0 基）的 type 在 `pc+4+8i`、
 *   raw 在 `pc+8+8i`。
 * ★ 只在**命中时**解析（不进每拍热路径）；它按**操作数类型**求值，不为任何脚本 / EA 开分支。
 */
bool instrHookSetOperandCapture(std::uint32_t handle, std::uint32_t count);

/** 读一条句柄的读数（`hits` / `restores` / `restore_conflicts` / `skips` / 最近一次采样）；没有该句柄 ⇒ false。 */
bool instrHookStats(std::uint32_t handle, InstrHookStatus* out);

/** 撤一条 hook（并把未还原的那次覆盖恢复）。没有该句柄 ⇒ false。 */
bool instrHookRemove(std::uint32_t handle);

/**
 * 释放**某个 owner** 的全部 hook，并把属于它的未还原覆盖结算掉（CAS：见 `restorePendingLocked`）。
 * ★ 这是 Run 收口的唯一入口（`PluginHost::releaseRunHooks`）：`fail` / `finish` / `quit` /
 *   预算超限 / 回调返回 `[]`（done）/ install 拒绝 / 卸载 / 进程退出都走它。
 */
void instrHookReleaseOwner(std::uint64_t owner);

/** 撤掉所有 hook（= 释放**全部** owner；并把未还原的写恢复）。进程级收口 / 纯测试夹具用。 */
void instrHookClear();

/** 当前所有 hook 的读数（安装顺序）。 */
std::vector<InstrHookStatus> instrHookList();

/**
 * ★ S0（缺陷 3）：告诉 runtime"这一趟构建到底在几个脚本派发点注入了 `lift_instr_hook`"。
 * 由 **AOT 的初始化路径**调一次（`aot_dispatch.cpp` 的 `ensureDispatchTable()` 把
 * `lift_pin.h` 的 `LIFT_AOT_PIN_INSTR_HOOK_SITES` 传进来）。`n == 0` ⇒ 注入面不存在
 * （`--no-s7` / 闭包没覆盖脚本派发 EA）⇒ `instrHookAddEx` 返回 `no_injection` 而**不是**一个
 * "装上了但永远 hits=0"的假句柄。
 * ★ **没人调** = 视作可用（纯 runtime / 测试夹具没有 AOT 生成形状可言；⛔ 不要让测试被迫先"打开"）。
 */
void instrHookSetInjectionSites(std::uint32_t n);

/**
 * ★ S0（缺陷 2 的另一半）：宿主侧的**持久写**落在当前 pending 覆盖的同一地址 ⇒ 主动撤销那次待恢复。
 * 语义 = "持久写赢过瞬时覆盖"（`ctx.edit.global.set` / 控制层 `global-set` 都是这一条）。
 * 由 `writeGlobal` 的唯一写点调（`runtime/script_globals.cpp`）⇒ 不要求调用方知道地址。
 * 为什么还要它（CAS 已经不会把别人的写盖回去了）：撤销让 pending **不再**挂着一个过时的 `raw`，
 * 否则下一次恢复会白读一次、而且 `hits/restores` 的账会显示"恢复过"（那是假读数）。
 * ★ S2c-2：pending 是**多槽**的（`State::pendings`）⇒ 本函数取消**所有** `addr` 相同的槽
 *   （同址合并后本来就只可能有一条，但语义按"所有"写 —— 别让将来的实现依赖"至多一条"）。
 */
void instrHookCancelPendingAt(std::uint32_t addr);

/** 有没有装 hook（热路径闸门；`lift_instr_hook` 只读这一位）。 */
bool instrHooksActive();

/**
 * ★ S2c-2：`Tick.patch`（**本条指令**的 one-shot 覆盖）。
 *
 * 语义 = 只在**本次派发**（`instrHookProbe` 的这一次 `on_hits`）生效：handler 里设、`on_hits`
 * 返回之后由 probe 应用（⛔ 不早于 handler —— handler 必须看到"打补丁前"的读数），下一拍派发前
 * 按 CAS 恢复。`handle` 必须是**本拍命中**的条目（`hit #` 与当前 probe 的序号相等），否则 false。
 *
 * 失败 ⇒ false + `*err` 静态字面量：
 *   `no_such_hook`（条目已撤）/ `not_hit`（不是本拍命中 / 不在派发中）/
 *   `once_tick`（`once` 的临时条目在 resolve 之后立刻撤 ⇒ 这次覆盖无处落地，⛔ 不假装收下）/
 *   `bad_target`（目标不可解析：下标越界 / 指针 0 / 全局池读不到）/
 *   `no_key`（本帧没有 ENC key ⇒ 不能把语义值写成 dword）/
 *   `too_many_slots`（本拍计划中的不同地址已到 `kMaxPatchSlots`）。
 * ★ 一个条目只有**一个** one-shot 位（同一 handler 多次调用 = 最后一次赢）；不同 handler 各自
 *   归到自己那条订阅（ui 层的 `tick_writer`），所以"同一 Tick 对象给多个 handler 用"不会互踩。
 */
bool instrHookSetTickPatch(std::uint32_t handle, InstrPatchKind kind, std::uint32_t index,
                           std::uint32_t value, const char** err);

/** 本拍 pending 槽的上限（同址合并后仍按"不同地址"计；超出 ⇒ 该 entry `skips += 1`）。 */
inline constexpr std::size_t kMaxPatchSlots = 8;

/**
 * ★ **持久写**：`tick.edit.local.set(index, value)` —— 写**当前 tick 那一拍**当前帧的 int local，
 * **立即生效、不登记恢复**（与 `instrHookSetTickPatch` 的 one-shot 正好相反：
 * 那条只活一条脚本指令、下一拍按 CAS 恢复；这条是真正的 guest 状态修改）。
 *
 * 窗口与 `instrHookSetTickPatch` **同一个**：只在 `instrHookProbe` 的 `on_hits` 里有效
 * （`state().dispatching && probe_frame && probe_mem`）；窗口外调用 ⇒ `not_hit`
 * —— 因为"当前帧"只在那一拍存在（⛔ 不缓存帧 / 不猜帧）。
 *
 * 判据（与 `InstrPatchKind::LocalInt` 同一份地址算术）：
 *   · `index < frame.int_count`；否则 `bad_target`（⛔ 不 clamp、⛔ 不写相邻槽）；
 *   · `frame.has_key`；否则 `no_key`（不能把语义值编成 dword）；
 *   · 地址 = `frame.int_base + 4 * index`；写入 `encodeInt(value, frame.key)`。
 *   · 写失败（地址不可写）⇒ `bad_target`。
 *
 * ★ **不进 `pendings`**：本函数写完就结束，下一拍 probe 的"恢复上一拍临时写"不会碰它。
 *   反方向也要对：若同一地址上**已经**挂着一个 pending（`on_hits` 之前 entry 循环里的持久 patch
 *   写的），本函数按与 `writeGlobal` 相同的口径把它**撤销**（`instrHookCancelPendingAt`）——
 *   "持久写赢过瞬时覆盖"，⛔ 不把这次写记成下一拍的 `restore_conflicts`。
 *   ⇒ 越界 / 无 key 时**一个字节都不写**（回执 `bad_target` / `no_key`，guest 保持原值）。
 * ★ 没有 `handle` 参数：它不绑定某条订阅，只作用于**本拍现场**；"这一拍是不是我"由调用方
 *   （QJS 侧的 stale Tick 门）保证。
 */
bool instrHookEditLocal(std::uint32_t index, std::uint32_t value, const char** err);

// =====================================================================================
// scriptlet（jmp 版 POC）：把一段指令流写到**远离脚本体的 guest 页**，入口 = 当前命中的
// `0x8C jmp`（把它的 raw 改成"跳到该页"），出口 = payload 尾条的 `jmp <原 raw>`（引擎自己把
// PC 设回去）。⛔ 不改 BIN、不复制 VM 派发器、不新增 EA —— payload 只是数据。
//
// 坐标与不变量（全部照 `data/spec/chapters/60-ops-frame.md` 的现行语义）：
//   · 指令 = `[u32 opcode][u32 type][u32 raw]×argc`，小端；type 0 的 raw **不过 ENC**；
//   · `jmp` 的 raw = `(target − body) >>> 2`（body = 帧 +0x00，见 `Frame::body`）；
//   · 入口帧 / locals / globals 全部沿用**当前帧**（scriptlet 不换帧）。
//
// ★ arena：`0x39000000`（`GuestLayout` 的 arena 与 AGERC 之间的空洞），8 槽 × 0x200 B；
//   首次使用时 `commitZeroed(0x39000000, 0x2000, RegionKind::Other, "scriptlet")`。
// ★ active 栈是**进程级**的（与 hook 表同一份状态）：scriptlet 内部派发对外不可见（probe 直接
//   return），离开 arena（回到脚本体）时弹出。`instrHookClear` / `instrHookReleaseOwner` 释放全部。
// =====================================================================================
enum class ScriptletOpKind : std::uint8_t {
    MovGlobal = 0,   // `mov (global-int id) value` —— 20 B（opcode 0x55、operand 1 type = **3**）
    CallScript = 1,  // `call-script id` —— 12 B（opcode 0x03）
    // ★ `call pos`（opcode 0x8F）—— 12 B。`pos` 与 `jmp` 的 raw 同一坐标：
    //   raw = (pos − 0x3C) >>> 2，目标 = **当前脚本体**（scriptlet 不换帧）内 `body + 4·raw`。
    //   调用把"下一条指令的位置"（= 本 op 的位置 + 3 个 dword）压进当前帧的返回栈；
    //   被调块以 `ret`（0x5）结束 ⇒ 回到 payload 里紧随本 op 的那条（通常是宿主自动加的尾条 `jmp`）。
    //   ⛔ 目标必须在当前脚本体 `[body, body+0x01000000)` 内、且不落在 scriptlet arena
    //   （见 `instrHookScriptlet` 的校验）；未知 / 越界 ⇒ `bad_op` / `bad_target`。
    CallGuest = 2,
    // ★ `mov (local-int id) value` —— 20 B（opcode 0x55），与 `MovGlobal` **同构**：只有 operand 1
    //   的 type 不同（**9** = local-int、3 = global-int），`raw` 也同位置。`id` = 当前帧的
    //   **int local 槽号** ⇒ 判据 `id < 帧的 int_count`，**由 `instrHookScriptlet` 按现场帧校验**
    //   （编码器是纯函数、拿不到帧 ⇒ 不查）；越界 ⇒ `bad_target`。
    //   ★ type 是 **9**（不是 1）：`age-format` 的 `getTypeLabel` 把 1 记作 **float**、9 记作 local-int，
    //   语料也逐字节如此（INFOIT.BIN 0x24E0 = `55 09 … 4C A4 … 0`，即 `mov (local-int a44c) 0`）。
    //   ★ 用途：在 INFOIT 帧里一次性写 `0xA44C`（tab）/ `0xA444`（滚动首行）这类当前帧 local。
    MovLocal = 3,
};

/** 一条 scriptlet 操作（白名单只有上面四种；⛔ `0x2 exit` / `0x9` / `0x1` 在 API 上不可表达）。 */
struct ScriptletOp {
    ScriptletOpKind kind = ScriptletOpKind::MovGlobal;
    std::uint32_t id = 0;     // MovGlobal / MovLocal（local 槽号）/ CallScript（脚本 id）
    std::uint32_t value = 0;  // MovGlobal / MovLocal
    std::uint32_t pos = 0;    // CallGuest（脚本内位置；与 `jmp` 的 raw 同坐标）
};

inline constexpr std::uint32_t kScriptletArenaEa = 0x39000000u;
inline constexpr std::uint32_t kScriptletArenaBytes = 0x2000u;  // commit 粒度（2 页）
inline constexpr std::uint32_t kScriptletSlotBytes = 0x200u;    // 单槽 0x200 B（44 B 例的 4 倍余量）
inline constexpr std::uint32_t kScriptletSlotCount = 8u;        // 8 槽 = 0x1000（commit 的一半）
inline constexpr std::uint32_t kScriptletMaxOps = 16u;          // 一条 scriptlet 最多 16 条 op
// ★ `tick.scriptletImage`：镜像 + 宿主自动追加的尾条 `jmp <入口原 raw>` 必须落进**一个**槽。
//   尾条 = 3 个 dword（`8C / 0 / raw`）= 12 B ⇒ 镜像本体的上界 = 0x200 − 12 = 0x1F4（500）。
inline constexpr std::uint32_t kScriptletTrailerBytes = 12u;
inline constexpr std::uint32_t kScriptletImageMaxBytes = kScriptletSlotBytes - kScriptletTrailerBytes;

/**
 * ★ `tick.scriptletImage(bytes, opts?)` 的可选 param（**构建期**把立即数留空、运行期填）。
 * `offset` = `bytes` 内的**字节偏移**，必须 4 字节对齐且 `offset + 4 <= bytes.length`；
 * `value` = **裸 u32**（⛔ 不过 ENC —— 目标是 type 0 的立即操作数，如
 * `mov (global-int b222) <mapId>`，见 `InstrPatchKind::ScriptArg` 的同一口径）。
 * ★ `present` = 调用方给了 `paramOffset`（`paramValue` 缺省 0）；
 *   `malformed` = 给了 `paramValue` 却没给 `paramOffset`（回执 `bad_param`，⛔ 不猜 0 偏移）。
 */
struct ScriptletImageParam {
    bool present = false;
    bool malformed = false;
    std::uint32_t offset = 0;
    std::uint32_t value = 0;
};

/**
 * ★ 纯编码器（**不碰 guest 内存**；`instrHookScriptlet` 与单测共用这一份）。
 * `ops[0..count)` + 尾条 `jmp resume_raw` 写进 `out`（大端/小端一律 u32 小端）。
 * 失败 ⇒ false + `*err`：`too_many_ops` / `bad_op` / `bad_target` / `out_full` / `null_out`。
 * ★ `bad_target` = `callGuest` 的 `pos` 不在脚本位置空间（`pos < 0x3C` / 超出 16 MiB / 未 4 字节对齐）；
 *   **body / 帧相关**的目标校验（`callGuest` 落在 arena、`movLocal` 的 `id ≥ int_count`）在
 *   `instrHookScriptlet` 里做（编码器拿不到 body / 帧）。
 * ⛔ 调用方（`instrHookScriptlet`）必须在写 guest 之前先过这里 —— 编码错位是静默的。
 */
bool instrHookScriptletBuild(const ScriptletOp* ops, std::size_t count, std::uint32_t resume_raw,
                             std::uint8_t* out, std::size_t cap, std::size_t* len, const char** err);

/**
 * ★ 从当前命中点起一段 scriptlet（**只在 `instrHookProbe` 的 `on_hits` 里调用**，与
 * `instrHookSetTickPatch` 同一个窗口）。成功 ⇒ payload 已写进 arena 槽、当前 `jmp` 的
 * `[PC+8]` 已登记 one-shot 覆盖（probe 在 handler 之后应用）、active 栈已压入一层。
 * 失败 ⇒ false + `*err`（静态字面量）：
 *   `no_such_hook` / `not_hit` / `once_tick` / `bad_entry`（不是 0x8C / type≠0 / 地址不可读 /
 *   body 不可换算）/ `bad_op` / `too_many_ops` / `no_slot`（8 层全占）/
 *   `bad_target`（`callGuest` 目标越界 / `movLocal` 的 `id ≥ 当前帧 int_count` / patch 注册失败）。
 */
bool instrHookScriptlet(std::uint32_t handle, const ScriptletOp* ops, std::size_t count,
                        const char** err);

/**
 * ★ 从当前命中点起一段**构建期已编码**的镜像（`tick.scriptletImage` 的宿主侧）。
 *
 * 与 `instrHookScriptlet` **共用**入口容器 / arena 槽 / active 栈 / one-shot 入口 patch / 恢复
 * （同一份安装尾段，⛔ 不是第二套执行器）；差别只是"字节早已编好"：拷贝 + 可选写 param + 尾条。
 *
 * 输入：`bytes[0..len)` = 指令流（u32 小端，**不含**尾条 `jmp`）；`len` 必须是 4 的倍数且
 * `≤ kScriptletImageMaxBytes`（0x1F4 = 500 —— 留 12 B 给宿主追加的尾条）。
 * 宿主在槽里追加 `8C / 0 / 入口原 raw`（12 B）当出口（引擎自己把 PC 设回去）。
 * `param` 见 `ScriptletImageParam`：拷贝后把**裸 u32** 写进 `bytes` 内的 4 字节对齐偏移。
 *
 * 失败 ⇒ false + `*err`（静态字面量）：
 *   `no_such_hook` / `not_hit` / `once_tick` / `bad_entry`（同 `instrHookScriptlet`）/
 *   `bad_bytes`（`len` 非 4 倍数 / 超过槽 − 尾条）/ `bad_param`（param 越界 / 未对齐 /
 *   只有 `paramValue`）/ `no_slot`（8 层全占）/ `bad_target`（入口 patch 注册失败等）。
 * ★ 失败时**不占槽、不压 active、不改入口**（`bad_bytes` / `bad_param` 连 payload 都不写）。
 */
bool instrHookScriptletImage(std::uint32_t handle, const std::uint8_t* bytes, std::size_t len,
                             const ScriptletImageParam& param, const char** err);

/** active 栈的深度（诊断 / 单测用；⛔ 不是性能判据）。 */
std::size_t instrHookScriptletActiveDepth();

/**
 * 派发点探针（**唯一调用方** = AOT 注入的 `lift_instr_hook`）。
 * 做的事：恢复上一次未还原的**全部**写 → 找命中的 hook → 采样 / 每条 entry 各执行一次覆盖并登记
 * 待恢复 → 一次 `on_hits` → 应用本拍 `tick.patch` 的 one-shot 覆盖（再各登记一个槽）。
 */
void instrHookProbe(X86& cpu);

}  // namespace lift

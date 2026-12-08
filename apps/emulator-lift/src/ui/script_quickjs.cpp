// emulator-lift · QuickJS 后端（A：QuickJS 内核）
//
// ★ `#include "quickjs.h"` **只**出现在私有头 `ui/quickjs_value.h` 里；本文件通过它拿到 C API，
//   并且**所有拥有所有权的 JSValue 局部一律是 `qjs::Value`**（用户 2026-11-18 裁决）：
//   一个 JSValue 一个所有者、拷贝 = JS_DupValue、move 置 undefined、析构 = JS_FreeValue。
//   ⛔ 本文件里不再出现"裸 JSValue 局部 + 手工 JS_FreeValue"（`qjs::Value` 实现内部除外）。
//
// 一、沙箱形状（context §2.3 的**实测反转**，与 `overlay-quickjs.md` §2.1 相反，以 context 为准）
//   1. `JS_NewContextRaw` + `JS_AddIntrinsicBaseObjects` 之后，**宿主**调 `JS_Eval` 会失败
//      （`TypeError: eval is not supported`）：`JS_Eval` 走 `JS_EvalInternal`，它要求
//      `ctx->eval_internal` 非空，而该字段**只由** `JS_AddIntrinsicEval` 设置（0.18.0
//      `quickjs.c` 的 `JS_AddIntrinsicEval` 在 `#ifndef QJS_DISABLE_PARSER` 里赋
//      `ctx->eval_internal = __JS_EvalInternal`，然后 `return 0`）。
//   2. ⇒ 必须 `JS_AddIntrinsicEval`（只为让**宿主**能编译脚本），随后把脚本可达的编译入口删掉：
//      `globalThis.eval` / `globalThis.Function` / `Function.prototype.constructor`。
//   3. ⛔ 只删 `globalThis.Function` **不够**：`(function(){}).constructor` 会从
//      `Function.prototype.constructor` 拿到同一个构造器，`('return 1')()` 即可重新编译源码。
//      ★ 删掉后 `(function(){}).constructor` **不是 undefined**（它会沿原型链落到
//      `Object.prototype.constructor` = `Object`，本文件不删它）；被钉住的是**行为**：
//      拿到的任何 `.constructor` 都不能把字符串编译成函数（调用 ⇒ TypeError）。
//   4. `Math.random` 也删（种子 = 宿主时间 ⇒ 不可复现）。`Date` / `RegExp` / `JSON` / `Proxy` /
//      `WeakRef` / TypedArrays / `performance` **没加**（`JS_NewContextRaw` 不装它们，本文件只加
//      BaseObjects + Eval + Promise）。
//      ★ 0.18.0 起 `BigInt` **不算"没加"**：`JS_AddIntrinsicBaseObjects` 自己会装它
//      （`quickjs.c:59170`）⇒ `typeof BigInt === "function"`、`1n` 字面量可用。
//   5. ★ `Promise` **加了、不删**（用户裁决 2026-11-19，反转切片的"先加后删"）：module 求值返回
//      Promise（本文件第五节），而且沙箱**不是安全边界**（用户裁决 2026-11-18：JS 没有宿主权限 ——
//      能力只来自注入的 `ui`/`game`，信任脚本）⇒ 先加再删只是"以后需要又得改回来"的额外特殊处理。
//      保留的删除只有**功能目的**：`Math.random`（确定性 / replay）、`eval` / `Function` /
//      `Function.prototype.constructor`（禁动态编译）。⛔ 不追删其它内建。
//      ⇒ `typeof Promise === "function"` 是新的**表面事实**（`tests/ui_script_quickjs.cpp` 记它）。
//
// 二、预算（context §5）
//   · 内存 16 MiB / 栈 512 KiB / 中断回调每 ~10000 条字节码一次（`JS_INTERRUPT_COUNTER_INIT`）。
//   · ★ **插件回调的 2 ms 用本线程 CPU 钟**（`pluginThreadCpuNs()`，2026-11-21 用户裁决）：
//     起点 = `call()` 里 `JS_Call` 之前，判据 = 中断回调拿**同一把 CPU 钟**比 —— 被 OS 抢占
//     不计（缺陷 `REQ-01M7VVDV69MJXRHNDGR50H7VHC`）。render 的 20 ms 仍用 `steadyNowNs()` 墙钟。
//   · ★ 超预算的报错不是我们抛的：0.18.0 的 `JS_ThrowInterrupted` 是 `quickjs.c` 内的 **static**
//     （`quickjs.h` 未导出）；上游约定是**中断回调返非 0** 时由引擎自己
//     `JS_ThrowInternalError("interrupted")` + `JS_SetUncatchableError`（`__js_poll_interrupts`）。
//     ⇒ 本文件的回调只做"查 deadline / op_limit，超了返 1"，得到的就是合同要的不可 catch 错误。
//   · op_limit 以"中断回调次数 × 10000"计（引擎不暴露精确字节码计数）：实际执行量落在
//     `[op_limit, op_limit + 10000)` 条之间 —— 这是**预算**，不是精确计量。
//
// 三、失败与异常（context §3 / §5）
//   · `JS_Eval` / `JS_Call` 返回 `JS_EXCEPTION` ⇒ **必须**取走（`qjs::takeException` 读 message +
//     stack），否则脏异常留在 ctx 上，下一次调用会读到上一次的异常。
//   · err 形状 = `<origin>: <message>\n<stack>`；`stack` 由引擎给 `<origin>:<line>:<col>`
//     （语法错与运行期错都带调用点）。同实例的下一次 `render` 必须在取走异常后照常工作。
//   · 宿主 C 函数不接 C++ 异常：`catch (...)` → `JS_ThrowTypeError` + 返 `JS_EXCEPTION`。
//
// 四、生命周期：`render` 的句柄在 `load` 时由 `qjs::Value` 持有；`shutdown` 先释放它（与 `game`），
//   再 `JS_FreeContext` / `JS_FreeRuntime`。`JS_DUMP_LEAKS` 只在 `#ifndef NDEBUG` 打开。
//
// 五、ES module（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 2 前半）
//   · **检测**：先按 classic 试编译（`COMPILE_ONLY`，不执行）；能编 ⇒ **classic 路径原样**。
//     classic 编不过时才问 `JS_DetectModule`（它把源码当 module 编一次，成功或"could not load
//     module"都算 module）⇒ module 路径。★ 为什么不是"只看 `JS_DetectModule`"：0.18.0 的实现
//     对**普通 classic 脚本也返 true**（`quickjs.c:64939` 先置 `is_module = true`），只用它会把
//     顶层 `function render(){}` 变成 module 作用域（不再挂 globalThis）⇒ 旧 UiScript（内部 hud 回退）语义变了。
//   · **解析**：module 名 = 入口 `origin`（内部 hud 回退脚本 / 默认 hud 的**真实文件路径**）；相对
//     specifier 按**导入方的模块名**做**纯文本**归一化（`.`/`..`、`/`·`\` 都认），再用
//     "入口 origin 的目录 = UI 根"做前缀检查。缓存 = 引擎的 `ctx->loaded_modules`（按归一化名），
//     所以同一文件被两条路径导入只求值一次，且我们的归一化必须**确定性**（否则缓存失效）。
//   · **拒绝**（`moduleNormalize` 抛 SyntaxError）：bare specifier / 绝对路径 / `data:` 等协议 /
//     `..` 逃出 UI 根 / 入口不是文件路径。err 形状仍是 `<origin>: <message>\n    at <file>:<line>:<col>`
//     —— 定位由**扫描导入方源码里的 specifier 字面量**得到（引擎的 resolve 期错误没有 JS 栈）。
//   · **求值 / Promise**：`JS_Eval(MODULE)` 返回 **Promise**（module 顶层 await 也是它）。必须
//     `JS_ExecutePendingJob` drain 到无 job，然后查 `JS_PromiseState`：REJECTED ⇒ 把 rejection 的
//     reason 按同一 err 形状报出来（⛔ 不许静默吞）；PENDING ⇒ 顶层 await 没有可执行来源，报错。
//     成功路径不留 job / 不持有 promise（值走 `qjs::Value`）。
//   · ★ module loader **只在 module 路径**装：classic 脚本仍没有 `import()`（旧行为不变）。
//   · ★ 命中 / 捕获（切片 2 后半）：`ui.rect({key})` 把 key 挂进 `Element`（命中区 = resolved
//     rect，`ui/hit.h`）；`game.click`（一次性 `{key,x,y}`）/ `game.hover` / `game.active` 是三个
//     只读 getter，读宿主每帧注入的快照。⛔ 本文件不实现 `kit.js`（JS 组件库）与剪贴板 / profile
//     接线（切片 3）。
#include "ui/script_quickjs.h"

#include "ui/quickjs_value.h"  // ★ 唯一 include quickjs.h 的头（本文件是它唯一的消费者）

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "host/budget.h"          // Budget（插件回调的预算形状；⛔ 不复述 2 ms / 100k）
#include "host/instr_hook.h"      // 指令点 → JS 的反向 sink（纯值 / 函数指针，无 JS 类型）
#include "core/vfs.h"             // openHostFileUtf8（module 文件读取走 UTF-8 宿主路径）
#include "core/cp932.h"           // utf8ToCp932（ctx.encodeCp932 的码表；⛔ 不在 TS 里维护第二张）
#include "ui/plugin.h"               // PluginScript / PluginCallHost（语言无关接口）

#include "host/font.h"
#include "ui/element.h"
#include "ui/raster.h"

namespace lift::ui {
namespace {

using qjs::Value;

// =======================================================================================
// 预算常量（context §5；数字写死，⛔ 不做 CLI 旋钮）
// =======================================================================================
constexpr std::size_t kMemoryLimitBytes = 16u << 20;  // 16 MiB
constexpr std::size_t kStackLimitBytes = 512u << 10;  // 512 KiB
// module 求值 / shutdown 的 microtask 上限（防脚本自循环把 load / 关闭挂死）。drain 语义见第五节。
constexpr int kMaxPendingJobs = 100000;
// 引擎每 `JS_INTERRUPT_COUNTER_INIT` 条字节码调一次回调（0.18.0 `quickjs.c:558`，值仍是 10000）；
// op_limit 以它为步长。
constexpr std::uint64_t kOpcodesPerInterrupt = 10000;
// **module 求值**的预算（REQ-01M8S9QVBJMZKH91JCPTYWWWJN）：每个 entry 一份窗口，比回调宽得多 ——
// 插件 module 顶层 legitimately 要建表，⛔ 不复用回调的 2 ms / 100k。
// · 墙钟 2 s 是主判据（native builtin 只烧时间、几乎不烧字节码，中断回调看不出来）；
// · op_limit 1 亿条是确定性兜底（按仓库自己的 2 ms ↔ 100k 口径 ≈ 同一量级的一对）；
// · 两者与回调预算**同一套字段**（`deadline_ns` / `op_limit`），中断回调一行不改 ——
//   module 窗口里 `cpu_deadline_ns` 恒 0，所以"哪把钟非 0 判哪把"不会与回调混淆。
constexpr std::uint64_t kModuleLoadDeadlineNs = 2'000'000'000ull;
constexpr std::uint32_t kModuleLoadOpLimit = 100'000'000u;

std::uint64_t steadyNowNs() {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch());
    return static_cast<std::uint64_t>(ns.count());
}

struct Impl;

Impl* implOf(JSContext* ctx) { return static_cast<Impl*>(JS_GetContextOpaque(ctx)); }

std::string toUtf8(JSContext* ctx, JSValueConst v) {
    std::string out;
    if (!qjs::toString(ctx, v, &out)) {
        qjs::clearException(ctx);
        return {};
    }
    return out;
}

// =======================================================================================
// Impl：一个脚本实例的全部状态（JS 值 + 本帧注入的读数 + 预算）。
// ★ 持有者 = `QuickJsScript`（`UiScript` 的实现），构造后不再移动 ⇒ 中断回调的 opaque 稳定。
// =======================================================================================
// ---- 插件：`ctx.once` 的待命中账 ----
// ★ 每条 once = 一条**临时** instr hook（handle 由 runtime 单调分配、永不复用 ⇒ 可直接做键）。
//   `promise` / `resolve` / `reject` 是 `JS_NewPromiseCapability` 的三个引用（我们各持一份）：
//   命中 / 超时 / owner 收口都必须把三份一起释放（`Value` 析构要 ctx ⇒ 必须在 FreeContext 之前清）。
// ★ 为什么 deadline 用 `steadyNowNs()`（墙钟）：timeout 是"等多久"的用户语义，与 2 ms 的 CPU
//   预算窗**不同源**（`budget.h` 头注的两把钟）。到期判定在 `pump()` 里做，⛔ 没有独立 timer。
struct OnceEntry {
    std::uint32_t handle = 0;
    Value promise;
    Value resolve;
    Value reject;
    std::uint64_t deadline_ns = 0;  // steadyNowNs() 绝对（timeoutMs 必填 > 0 ⇒ 恒非 0）
    std::uint64_t serial = 0;       // 日志 / 诊断的唯一性（`once #N`）
    // ★ P0：与 `ctx.at` **同一份**形状（`readAtWhere` 的产物）。`{script}` = 该脚本的**下一条**
    //   指令（第一次命中就 resolve）⇒ 替代 v1 `atReadPoint("any")` 的"下一拍采样"。
    lift::InstrHookWhere where;
    std::uint32_t timeout_ms = 0;
};

// ---- 插件（P0）：`ctx.delay(ms)` 的待到期账 ----
// ★ 语义（父级裁决）：**墙钟** `Promise<void>`；不是 trigger、不 fail Run；由既有泵推进
//   （读点 / render 边界）——⛔ 没有独立 timer。**NON-DIFFABLE**（注入 / 时序不在判据里）。
// ★ key = serial（单调、永不复用）；deadline 用 `steadyNowNs()`（与 `OnceEntry` 同一把钟）。
//   `resolve` 是唯一的 JS 引用；到期由 `runDelayDue` 摘账 + resolve（continuation 在**同一个泵**的
//   drain 里跑）。Run 收口时整表清掉（**不 resolve**、也不再跑 JS；见 `PluginScript::onRunClosed`）。
struct DelayEntry {
    std::uint32_t serial = 0;
    Value resolve;
    std::uint64_t deadline_ns = 0;  // steadyNowNs() 绝对
    std::uint32_t ms = 0;
};
// ---- 插件（P1-fix S2）：`ctx.waitAny(arms, { timeoutMs })` 的待命中账 ----
// ★ 语义（父级裁决）：`arms: AtWhere[]`（≥1）；**第一条命中胜出**，立刻撤掉其余臂的临时 hook；
//   返回 `{ index, tick }`；`timeoutMs` 必填 > 0 ⇒ 到期 reject（reason 列出 arms），由泵 drain
//   之后 fail Run（与 `once` 的"失败截止"同一条）。门 = Run 侧入口；计入 `hasPendingWork`。
// ★ 实现 = **一组** `InstrHookKind::Once` 临时 hook（与 `ctx.once` 同一个 kind：被动观察者、
//   不参与 at 链、算 Run 存活）+ 一条组账。⛔ 不复用 `onces` 的 1 句柄 : 1 账（多臂要一个整体结算）。
// ★ `handles` / `wait_any_arms`（handle → 组 + 臂序）是**同一条账的两半**：正常结算（命中 / 超时）
//   必须**先摘两半、再撤 hook**（与 `runOnceResolve` 同一条纪律）⇒ `on_released` 不会把这次
//   正常结算当成"被 `hook.clear()` 撤掉"而再 reject 一次。
struct WaitAnyEntry {
    std::vector<std::uint32_t> handles;  // 各臂的临时 hook（下标 = arm index）
    Value promise;
    Value resolve;
    Value reject;
    std::uint64_t deadline_ns = 0;  // steadyNowNs() 绝对（timeoutMs 必填 > 0 ⇒ 恒非 0）
    std::uint32_t timeout_ms = 0;
    std::uint64_t serial = 0;       // 组号（日志 / 诊断）
    std::string arms_text;          // `describeAtWhere` 的列表（timeout reason 用）
};
// handle → 它属于哪个组 / 第几条臂。`on_released` 只认这张表（`wait_anys` 按组号键）。
struct WaitAnyArmRef {
    std::uint64_t serial = 0;
    std::uint32_t index = 0;
};

// ---- per-plugin profile（`--plugin-profile`）：⛔ 关着时一个字节都不碰 ----
// ★ 单位 = 宿主墙钟纳秒（`lift::plugin::pluginNowNs()`）；与 2 ms 的 CPU 钟**不同源**
//   （⛔ 不要交叉相减、⛔ 不拿它判超预算）。
struct ProfileStat {
    std::uint64_t calls = 0;
    std::uint64_t total_ns = 0;
    std::uint64_t max_ns = 0;
    std::uint64_t last_ns = 0;  // 最近一次**结算**的样本
};
// 一类入口 = 一个桶。
enum class ProfileKind : std::uint8_t { Start = 0, Tick = 1, Render = 2 };
// 下标 = `Impl::plugins` 下标（恒等长；见 `jsGlobalRegisterPlugin` 的 push_back 同一处）。
struct ProfileSlot {
    ProfileStat start;
    ProfileStat tick;
    ProfileStat render;
};
// 无归属（`ctx.at` 在 pump / task continuation 里登记时 `active_plugin` 为空 ⇒ 无下标）。
constexpr std::size_t kNoPluginIndex = static_cast<std::size_t>(-1);

// ---- 插件（S2c）：`ctx.at` 的一条同步订阅 ----
// ★ 与 `once`（被动观察者）**分开**：at 订阅参与链、算 Run 存活、
//   失败摘**整条**订阅。`serial` 只给日志唯一性（`at #N`；`PluginHost::log` 会对连续同文去重）。
struct AtSub {
    Value handler;
    std::uint64_t serial = 0;
    std::string where;          // 日志 / 诊断用（`ctx.at script=… pos=0x… handle=N`）
    std::string plugin;         // 注册项名字（日志归属；多插件共享一个 context）
    // ★ per-plugin profile 的归因键：登记时 `active_plugin` 对应的 `plugins` 下标。
    //   无归属（pump / task continuation 里登记）⇒ `kNoPluginIndex` ⇒ 这个订阅的 tick 样本丢弃。
    //   ⛔ 不在派发时按 `active_plugin` 反查（同名 / 嵌套都会串）。
    std::size_t profile_index = kNoPluginIndex;
    bool warned_async = false;  // B-5 的一次性 warn（handler 返回 Promise）
};

// ---- 插件（S2c）：Tick 的**值**表（serial → TickRef）----
// ★ `Impl::ticks` 只在一次 tick 入口内非空；入口末尾（drain 之后）`clear()` ⇒ "表里查不到" = stale。
//   ⛔ 不存 `const InstrHit*`：`InstrHit::script` 的生命周期 = 本次 `on_hits`，而条目/Frame 都可能
//   在本入口内失效（`off` / handler 失败 / once resolve）⇒ 值拷贝（含 `std::string`）。
struct TickRef {
    std::uint32_t handle = 0;
    std::uint32_t script_id = 0;
    std::uint32_t pos = 0;
    std::uint32_t opcode = 0;
    bool opcode_ok = false;
    std::string script;
    lift::InstrLocalView local;
    // ★ S2c-2 复审 F2：这个 Tick 是 `ctx.once` resolve 交出来的。一旦 `once` 命中，临时条目在
    //   resolve 之后**立刻**撤（`runOnceResolve`）⇒ 覆盖没有落地的地方。`tick.patch` 必须据这位
    //   回执 `once_tick`（⛔ 不退化成 `no_such_hook` —— 那是"句柄不存在"，会误导插件作者去查 id）。
    bool once = false;
};

struct Impl {
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    Value render;        // globalThis.render（持有引用）
    Value game_obj;      // 全局 `game` 的 getter 返回它（⛔ 每帧不重建）
    std::string origin;  // 错误里的文件名（hud 回退脚本路径 / `builtin:hud`）

    // ---- ES module（只在 module 路径启用；classic 路径连 loader 都不装 ⇒ 旧语义不变）----
    // ★ 单入口（classic / hud 回退）只有一个根；多入口插件 = **plugin 根**（若有，2026-11-28 起）
    //   + 每个入口目录的并集（外部路径 / 夹具的兜底）。相对 import 仍按 base 的目录解析。
    std::vector<std::string> module_roots;
    bool module_entry_is_path = false;                 // origin 是文件路径（而不是 `builtin:hud`）
    std::map<std::string, std::string> module_sources;    // 归一化 module 名 → 源码（只为错误定位）
    std::map<std::string, std::string> module_import_at;  // 归一化 module 名 → 首次导入点
    std::string module_error_at;                          // resolve 期拒绝的 `<file>:<line>:<col>`

    // ---- 插件（v2 最终：一个 context + N 个自注册 module）----
    // ★ 每个 module 在顶层调 `registerPlugin({ name, start?, render?, settings? })`；收集顺序 = 求值顺序。
    //   `builtin` = 内置 `settings`（readout 照打；`callbacks()` 诊断只数用户插件）。
    struct PluginRegistration {
        std::string name;
        Value start;
        Value render;
        bool has_start = false;
        bool has_render = false;
        bool builtin = false;
        // `registerPlugin({ settings })` 的声明（装载期归一；空 = 没有 settings 成员）。
        // ★ 被整条丢弃的 spec 仍留在这里（`domain` 为空）—— 只为把 `warnings` 带给宿主。
        std::optional<lift::ui::PluginSettingsSpec> settings;
    };
    std::vector<PluginRegistration> plugins;
    std::string active_plugin;      // 正在执行的注册项（`log` / 错误归属；入口外为空）
    // ---- per-plugin profile（`--plugin-profile`）----
    // ★ `profile_slots.size() == plugins.size()` 是**结构不变量**：分配点 = `jsGlobalRegisterPlugin`
    //   的 `plugins.push_back` 同一处（⛔ 不在装载末尾 `resize` —— 那要求"装载后不再注册"）。
    // ★ 关着时 `profile_on == false` ⇒ 不建槽、不取钟、不记一笔（只有调用点的一次 bool 判断）。
    bool profile_on = false;                  // 装载期定值（`PluginLoadOptions::plugin_profile`）
    std::uint64_t profile_generation = 0;     // `resetPlugins()` ++；跨代样本丢弃
    std::vector<ProfileSlot> profile_slots;   // 下标 = plugins 下标（POD，无 JS 值 ⇒ 不参与释放顺序）
    // ★ `active_plugin` 的**数字孪生**：只给归因用（名字可重复）。与 `active_plugin` **同点**
    //   保存-恢复（`call` / `renderFrame` / `runInstrHits` 三处）。
    std::size_t active_plugin_index = kNoPluginIndex;
    bool register_builtin = false;  // 正在求值内置 `settings` module（registerPlugin 据此打标）
    Value plugin_params;        // `ctx.params`（装载期建；属性只读）
    Value ui_data;              // `ctx.ui.state` 的数据面（宿主本地 JS 状态；⛔ 不进 guest）
    std::set<std::string> ui_visible;                // `ctx.ui.visible(id)` 的宿主侧集合
    lift::ui::PluginCallHost* call_host = nullptr;   // 只在入口期间非空（`ctx.*` 的来路）
    // ---- 插件：异步面（once / task）----
    // ★ `onces`：handle → 待命中的 once（命中 / 超时 / owner 收口都删除；见 `OnceEntry`）。
    // ★ `tasks`：`ctx.task(fn)` 返回的 Promise（**顺序无关**、用 `JS_IsStrictEqual` 去重）。
    //   每个入口末尾 drain 之后检查 settle（`settleTasks`）：fulfilled ⇒ 移除；rejected ⇒ fail Run。
    // ★ `current_run_ctx`：`call()` 里造的那个 RunCtx —— `ctx.task(async (ctx) => …)` 必须传
    //   **同一个**对象（同一个 `now` 快照 / 同一个 `state`），⛔ 不重建第二个。
    std::map<std::uint32_t, OnceEntry> onces;
    std::uint64_t next_once_serial = 1;
    // ---- 插件（P0）：`ctx.delay(ms)`（见 `DelayEntry`）----
    std::map<std::uint32_t, DelayEntry> delays;
    std::uint32_t next_delay_serial = 1;
    // ---- 插件（P1-fix S2）：`ctx.waitAny(arms, { timeoutMs })`（见 `WaitAnyEntry`）----
    // ★ 组号 → 账；handle → (组号, 臂序)。两半必须在同一步摘（正常结算先摘再撤 hook）。
    std::map<std::uint64_t, WaitAnyEntry> wait_anys;
    std::map<std::uint32_t, WaitAnyArmRef> wait_any_arms;
    std::uint64_t next_wait_any_serial = 1;
    // ---- 插件（P0）：**Run 侧入口**作用域（H1/H2 的落点）----
    // ★ 谁能调"注册 / 控制"面（`once` / `at` / `task` / `finish` / `fail` / `quit` / `profile` /
    //   `appdata.stat` / `config` / `delay`）：`call()`（Run 回调）、`runInstrHits()`（tick handler）、
    //   `pumpImpl()`（泵 / task continuation）里为 true；`renderFrame()` 里**恒 false**
    //   （⇒ 存下来的 RunCtx 在 render 里仍 TypeError）。
    // ★ 嵌套保存-恢复（`RunEntryScope`）：一次入口里再进一次入口不会把外层的门提前关掉。
    // ⛔ 不要拿 `PluginHost::inCallback()` 当这个门：它只在 `start` / `onTrigger` 里为真，而 v2 的
    //   task continuation / 泵 / tick handler 都要求这些面可用（父级裁决 H1/H2 取消）。
    bool in_run_entry = false;
    std::uint64_t pump_serial = 0;  // 泵里的失败日志唯一性（`pump #N`；`PluginHost::log` 会去重）
    std::vector<Value> tasks;
    Value current_run_ctx;
    // ---- 插件（S2c）：同步订阅面（`ctx.at` / `ctx.off`）+ Tick 代际 ----
    // ★ `at_subs`：handle → 订阅（参与链、算 Run 存活、失败摘整条）。
    //   erase / clear ⇒ `Value` 析构 ⇒ 必须在 `JS_FreeContext` 之前清（`once` / `ticks` 同一纪律）。
    std::map<std::uint32_t, AtSub> at_subs;
    std::uint64_t next_at_serial = 1;  // `at #N`（日志唯一性；⛔ 不复用）
    // ★ `chain_step`：只在一个 at handler 的 `JS_Call` 期间 `active` ⇒ `next()` 在链外必然抛。
    //   `continued` 是一次派发里"这条 handler 要求继续"的位（二次调用 = 幂等）。
    struct ChainStep {
        bool active = false;
        bool continued = false;
    };
    ChainStep chain_step;
    // ★ `ticks`：serial → 本入口内的 Tick 值（见 `TickRef`）。入口末尾 clear ⇒ stale。
    std::map<std::uint32_t, TickRef> ticks;
    std::uint32_t next_tick_serial = 1;
    // ★ S2c-2：**当前正在跑的 handler 的订阅句柄**（`tick.patch` 的归属；0 = 不在 handler 里）。
    //   为什么需要：一次派发只有一个 Tick 对象（全链共享），而 `tick.patch` 的 one-shot 标记落在
    //   **条目**上 ⇒ 必须知道"这个 handler 是哪一条订阅"，否则链上第二个 handler 的 patch 会归到
    //   `tick.id`（第一个订阅）身上。嵌套派发时与预算字段一起保存-恢复。
    std::uint32_t tick_writer = 0;
    // ★ 本实例的**主线程** id（施工图 R1）：probe 若不是在本线程上跑（音频 feeder / 别的执行流），
    //   ⛔ 不在上面跑 JS。`createImpl` 在末尾设一次（两条 loader 共用它）。
    std::thread::id owner_thread{};
    // ---- 插件（C2b）：render 的 `ctx.read` / `ctx.log` 来路 ----
    // ★ **非拥有**；由 `PluginScript::setCallHost` 在 init 时设（生产 = `PluginHost`）。
    //   render 期间它临时成为 `call_host`（回调外没有别的 ctx）；回调期间由 `call()` 的形参覆盖。
    lift::ui::PluginCallHost* call_host_persistent = nullptr;
    // ---- 渲染面的 config 桥（D2，2026-11-25）----
    // ★ `render_bridge` = 本帧 render 用的桥（**非拥有**）。为什么留到 render 返回之后：
    //   `UiScript::flushConfig` 在 present_sdl 的"render 之后"调，那时 `current` / `call_host`
    //   都已经复位 ⇒ 桥必须在这里缓存（⛔ 不靠 `current` 再解析一次）。
    //   nullptr = 这一帧没有桥 ⇒ flush 是 no-op。
    // ★ 消费者 = **两条渲染面**：经典回退 HUD 的 `host.config` 与 `RenderCtx.config`（2026-11-26
    //   加回；父级裁决：它挡住 `--plugin hud` 下最基本的设置页 / 预配置）。两者**同一份**
    //   `makeConfigObject(impl, /*render=*/true)` ⇒ 同一套校验 / 转换 / 回执。
    lift::plugin::ConfigBridge* render_bridge = nullptr;

    // 本帧注入（getter 读它们；render 结束一律复位）
    UiBuilder* builder = nullptr;
    const UiFrameReadings* current = nullptr;
    FontEngine* font = nullptr;

    // 预算（`setBudget` 写入；interrupt 回调读）。★ 两把钟**分开存**（⛔ 混用会立刻误判）：
    //   · `deadline_ns` = **墙钟**绝对 deadline —— `UiScript::setBudget`（render）的口径，`steadyNowNs()`；
    //   · `cpu_deadline_ns` = **CPU** 绝对 deadline —— 插件回调的 2 ms（2026-11-21 用户裁决），
    //     `pluginThreadCpuNs()`；只在 `call()` 的 JS 体窗口内非 0，回调结束即清 0。
    std::uint64_t deadline_ns = 0;
    std::uint64_t cpu_deadline_ns = 0;
    // ★ **宿主调用暂停**（2026-11-25，`REQ-01M86VRT1YP53CJS0M885FCCJM`）：`ctx.profile.end` 这类
    //   **宿主能力**在用户 JS 本体里被调用，它们自己的 CPU（生成报告 + 写剪贴板）**不计入** 2 ms ——
    //   与"模块装载 / ctx 构造不计"同一原则（`runtime/budget.h` 头注）。每次 `call()` 归零；
    //   宿主调用前后各取 `pluginThreadCpuNs()`，差值累加到这里（`HostPause`）。
    //   ⛔ 只减**宿主段**：用户 JS 自己的时间一分不减（中断回调也要减同一个数，见 `interruptHandler`）。
    std::uint64_t paused_ns = 0;
    std::uint32_t op_limit = 0;
    std::uint64_t ops = 0;  // 已执行的"中断步长"数（× 10000 = 近似字节码条数）
    bool overran = false;   // 本帧是否被预算打断（`render` false 的原因之一）

    // ---- 回调耗时诊断（REQ-01M7VVDV69MJXRHNDGR50H7VHC 待查 #3；⛔ 默认不读、不进 --help）----
    std::uint64_t module_load_ns = 0;  // 模块装载（编译 + resolve + 求值 + drain）；**在预算起点之前**

    ~Impl() { shutdown(); }

    // 幂等：释放持有的 JS 值 → 释放 context → 释放 runtime。
    void shutdown() {
        // ★ S2a：**第一行**摘 sink（必须早于 `JS_FreeContext`、也早于任何值释放）：
        //   之后任何 probe / releaseOwner 都不许回调进一个正在拆的 Impl。
        //   `shutdown` 可能被调两次（`QuickJsPluginScript::shutdown` + `~Impl`）⇒ 注销必须幂等。
        lift::instrHookRemoveSink(this);
        if (ctx != nullptr) {
            // ★ microtask 必须在 `JS_FreeContext` 之前清空：module 求值已由 load drain；这里兜住
            //   render 期触发的动态 `import()` 一类残余 job（⛔ 不把 pending job 留给
            //   `JS_FreeRuntime`；0.18.0 实测不 assert，但"没有 pending job"才是显式不变量）。
            for (int i = 0; i < kMaxPendingJobs; ++i) {
                JSContext* job_ctx = nullptr;
                if (JS_ExecutePendingJob(rt, &job_ctx) == 0) break;
            }
            qjs::clearException(ctx);
            // ★ 先释放值、再忘掉 ctx：`Value` 析构时不能碰到已经被 Free 的 ctx。
            render.invalidate();
            game_obj.invalidate();
            // 插件面：与上面同一时刻、同一个理由（顺序无关，全部在 FreeContext 之前）。
            plugins.clear();
            active_plugin.clear();
            active_plugin_index = kNoPluginIndex;
            // ★ per-plugin profile 的账是 POD（无 JS 值）⇒ 与 `plugins` 同一处清，便于审"两个向量
            //   永远同寿命"；`profile_on` / `profile_generation` 不动（对象要销毁了）。
            profile_slots.clear();
            plugin_params.invalidate();
            ui_data.invalidate();
            // ★ at 订阅 / Tick 值表必须在 `JS_FreeContext` 之前清（前者持有 `Value`）。
            //   正常路径已经由 `on_released` 逐条清；这里兜住"宿主先拆脚本"的顺序。
            at_subs.clear();
            ticks.clear();
            chain_step = ChainStep{};
            // ★ S2b：once / task 持有的 JS 值也必须在 FreeContext 之前释放（与 hook handler 同一条）。
            //   正常路径已经由 `on_released` / `settleTasks` 逐条清；这里兜住"宿主先拆脚本"的顺序。
            onces.clear();
            // ★ P0：`ctx.delay` 的 resolve 也是 `Value` ⇒ 必须在这一行之前释放（不 resolve、不跑 JS）。
            delays.clear();
            // ★ P1-fix S2：`ctx.waitAny` 的 promise/resolve/reject 同样是 `Value` ⇒ 同一时刻释放。
            //   正常路径已由 `on_released`（整组被撤 ⇒ reject） / 命中 / 超时逐组清；这里兜住
            //   "先 shutdown、后 releaseOwner"的顺序。
            wait_anys.clear();
            wait_any_arms.clear();
            tasks.clear();
            current_run_ctx.invalidate();
            JS_FreeContext(ctx);
            ctx = nullptr;
        }
        if (rt != nullptr) {
            JS_FreeRuntime(rt);
            rt = nullptr;
        }
        builder = nullptr;
        current = nullptr;
        call_host = nullptr;
        call_host_persistent = nullptr;
        render_bridge = nullptr;
        ui_visible.clear();
    }

    // ★ P0：Run 收口 ⇒ 丢掉**不再推进**的 `ctx.delay`（不 resolve、也不再跑 JS）。
    //   为什么要清：那些 `resolve` 是 `Value`（必须在 `JS_FreeContext` 之前释放）；而且"Run 已
    //   收口还在账上"会让 `hasPendingWork()` 永远真（readout 只能等 `--time-limit`）。
    void clearDelays() { delays.clear(); }
    // ★ P1-fix S2：Run 收口 ⇒ 丢掉 `waitAny` 的组账（**不 resolve、也不再跑 JS**）。
    //   正常路径 `releaseRunHooks` 会先 `instrHookReleaseOwner` ⇒ `on_released` 逐组 reject + 摘账；
    //   这里兜住"没有 hook 可撤 / 顺序不同"的残余（与 `clearDelays` 同一条纪律）。
    void clearWaitAnys() {
        wait_anys.clear();
        wait_any_arms.clear();
    }
};

// 结算一次 per-plugin profile 样本（三处入口共用**这一份**；定义必须在 `Impl` 之后）。
// ★ 越界 / 无归属 / 跨代 一律**静默丢弃**（⛔ 不为了"记上"去猜归属）：
//   · `index >= profile_slots.size()`：无归属（pump / task continuation 里登记的 at、或已 shutdown）；
//   · `generation != profile_generation`：窗口内有 `resetPlugins()`（半截样本跨了清零点，归属无法判定）。
void recordProfile(Impl& impl, std::size_t index, ProfileKind kind, std::uint64_t generation,
                   std::uint64_t ns) {
    if (!impl.profile_on) return;                       // 双保险（调用点已判）
    if (index >= impl.profile_slots.size()) return;      // 无归属 / 已 shutdown
    if (generation != impl.profile_generation) return;   // 窗口内 reset ⇒ 丢弃
    ProfileSlot& slot = impl.profile_slots[index];
    ProfileStat* s = kind == ProfileKind::Start   ? &slot.start
                     : kind == ProfileKind::Tick  ? &slot.tick
                                                  : &slot.render;
    ++s->calls;
    s->total_ns += ns;
    if (ns > s->max_ns) s->max_ns = ns;
    s->last_ns = ns;
}

// `ProfileStat`（宿主内部账）→ `PluginProfileCounters`（`ui/plugin.h` 的语言无关读数；逐字拷）。
PluginProfileCounters profileCountersOf(const ProfileStat& stat) {
    return PluginProfileCounters{.calls = stat.calls,
                                 .total_ns = stat.total_ns,
                                 .max_ns = stat.max_ns,
                                 .last_ns = stat.last_ns};
}

// ★ P0：**Run 侧入口**作用域（H1/H2 取消的落点）。`value=true` 用于 `call()` / `runInstrHits()` /
//   `pumpImpl()`；`value=false` 用于 `renderFrame()`（render 永不打开 Run 侧门）。
// ★ 保存-恢复而不是"进入置 true、返回置 false"：入口可能嵌套（tick handler 里经宿主能力再进一次
//   入口；render 边界的泵就在 render 里跑）⇒ 嵌套时内层退出必须把外层的值放回。
struct RunEntryScope {
    Impl* impl = nullptr;
    bool prev = false;
    RunEntryScope(Impl* i, bool value) : impl(i), prev(i->in_run_entry) { i->in_run_entry = value; }
    ~RunEntryScope() {
        if (impl != nullptr) impl->in_run_entry = prev;
    }
    RunEntryScope(const RunEntryScope&) = delete;
    RunEntryScope& operator=(const RunEntryScope&) = delete;
};

// ★ tick handler 的写面只有 `Tick`（`tick.edit/input/patch`）：RunCtx 没有写面，所以这里不需要
//   额外的"tick 入口禁止写"开关。

// ★ S2a/S2c：sink 的自由函数（`createImpl` 要用，所以前置声明；定义在 hook trampoline 段之后，
//   因为 `runInstrHits` 要用 `defineReadOnly` / `setFunction` / `drainPendingJobs`）。
//   `on_hits` 是**批量**（一次派发一次调用）：链需要"这批就是全部命中"这个事实（A-3）。
void implOnInstrHits(void* user, const lift::InstrHit* hits, std::size_t count);
void implOnInstrReleased(void* user, std::uint32_t handle);

// ---------------------------------------------------------------------------------------
// **宿主调用暂停**（RAII）：一个宿主能力的调用把本线程 CPU 时间加进 `Impl::paused_ns`。
//
// ★ 口径（`runtime/budget.h` 头注 / 用户裁决 2026-11-25）：2 ms 只罩**用户 JS 本体** ⇒ 用户 JS
//   **调用宿主**，宿主替它干活的那段 CPU（`ctx.profile.end` 生成报告 + 写剪贴板；以后同形的
//   宿主能力按同一原则接进来）不算用户 JS 的时间。⛔ 这不是"放宽 2 ms"：真正的 JS 忙循环
//   （不调宿主）一分不少地记在预算里（`plugin/callback-js-band` / `plugin/callback-cpu-budget`）。
// ★ 为什么必须在**中断回调里也减同一个数**：宿主调用期间没有字节码在跑 ⇒ 中断回调不会被调；
//   但宿主返回之后 `pluginThreadCpuNs()` 已经涨了 2.5 ms ⇒ 不减就会在下一次中断**误判**超时。
//   两处用的是同一个 `paused_ns`，所以"宿主段不计"是**一个**口径，不是两处各算一次。
// ★ 用 RAII 而不是手工成对：`ctx.*` 的宿主调用会 `throw`（`catch (...)` 在 trampoline 上），
//   手工写法在异常路径上会漏减 ⇒ 那次回调的宿主成本又算回用户 JS 头上。
// ---------------------------------------------------------------------------------------
struct HostPause {
    Impl* impl = nullptr;
    std::uint64_t start_ns = 0;
    bool active = true;
    explicit HostPause(Impl* i) : impl(i), start_ns(lift::plugin::pluginThreadCpuNs()) {}
    ~HostPause() { stop(); }
    // 中途让出（"这段其实会跑用户 JS"）：累计已 pause 的部分，之后 resume 重新起算。
    void stop() {
        if (!active) return;
        active = false;
        const std::uint64_t end_ns = lift::plugin::pluginThreadCpuNs();
        if (impl != nullptr && end_ns >= start_ns) impl->paused_ns += end_ns - start_ns;
    }
    void resume() {
        if (active) return;
        active = true;
        start_ns = lift::plugin::pluginThreadCpuNs();
    }
    HostPause(const HostPause&) = delete;
    HostPause& operator=(const HostPause&) = delete;
};

// ---------------------------------------------------------------------------------------
// 回调耗时诊断（`REQ-01M7VVDV69MJXRHNDGR50H7VHC` 待查 #3）
//
// ★ 本文件只**量**并填 `callbackDiag()`；**输出**在 `plugin_host.cpp` 的 `runCallback`
//   —— 那里量的 `host_ns` 是宿主段窗口，判据用的 `js_cpu_ns`（**CPU 钟**）是本文件切出来的
//   **用户 JS 本体**；`js_ns`（墙钟）只是对照读数（wall 大 / cpu 小 = 被 OS 抢占）。
// ★ 预算起点在 `call()` 的 `js_start_cpu_ns`（JS_Call 之前，`pluginThreadCpuNs()`）；
//   `inner_ns` 仍从进入 `call()` 量（build + js + collect），它只是读数、⛔ 不是预算窗。
// ---------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------
// 中断回调：每 ~10000 条字节码一次。返非 0 ⇒ 引擎自己抛 "interrupted" 并置不可 catch
// （见文件头第二节；`JS_ThrowInterrupted` 在 0.18.0 仍是 static，宿主无法直接调）。
// ★ 0.18.0 的签名变更（release notes PR #1802）：`JSInterruptHandler` 的**第一个参数从
//   `JSRuntime*` 改成 `JSContext*`**（`quickjs.h:1192`，`JS_SetInterruptHandler` 在 `:1193`）。
//   我们只需要那个不透明的 `Impl*`，它由 `JS_SetInterruptHandler` 原样传回（第三个参数），
//   所以回调体一行不改 —— 语义（deadline / op_limit / overran）完全不变。
// ---------------------------------------------------------------------------------------
int interruptHandler(JSContext* /*ctx*/, void* opaque) {
    Impl* impl = static_cast<Impl*>(opaque);
    if (impl == nullptr) return 0;
    impl->ops += kOpcodesPerInterrupt;
    // ★ 两把钟各判各的（⛔ 不要用同一把 now 去比两个 deadline）：
    //   · `deadline_ns` = render 的**墙钟** deadline（`UiScript::setBudget`，`present_sdl` 给）；
    //   · `cpu_deadline_ns` = 插件回调的 **CPU** deadline（`call()` 里从 `pluginThreadCpuNs()` 起算）。
    //   2026-11-21：2 ms 改用 CPU 钟（缺陷 `REQ-01M7VVDV69MJXRHNDGR50H7VHC`）⇒ 若这里仍拿
    //   `steadyNowNs()` 去比 CPU 起点算出的 deadline，第一次中断就会误判（CPU 读数比墙钟小几个数量级）。
    if (impl->deadline_ns != 0 && steadyNowNs() >= impl->deadline_ns) {
        impl->overran = true;
        return 1;
    }
    if (impl->cpu_deadline_ns != 0) {
        // ★ 扣除**宿主调用暂停**（`Impl::paused_ns`；`ctx.profile.end` 一类宿主能力）：
        //   deadline = `js_start_cpu_ns + budget`，而 `paused_ns` 是从同一把 CPU 钟量出来的
        //   ⇒ 比较 `(now - paused) >= deadline` 等价于"把 deadline 按暂停顺延"。
        //   ⛔ 不减用户 JS 自己的时间：`paused_ns` 只在 `HostPause` 的构造→析构之间增长。
        const std::uint64_t cpu_now_ns = lift::plugin::pluginThreadCpuNs();
        const std::uint64_t js_cpu_now_ns =
            cpu_now_ns >= impl->paused_ns ? cpu_now_ns - impl->paused_ns : 0;
        if (js_cpu_now_ns >= impl->cpu_deadline_ns) {
            impl->overran = true;
            return 1;
        }
    }
    if (impl->op_limit != 0 && impl->ops >= impl->op_limit) {
        impl->overran = true;
        return 1;
    }
    return 0;
}

// =======================================================================================
// 宿主侧小工具（每个都查返回码；失败 = 返回 false + 填 err，且 ctx 上的异常已清）
// =======================================================================================
bool setProperty(JSContext* ctx, JSValueConst obj, const char* name, Value value, std::string* err) {
    if (!qjs::setProperty(ctx, obj, name, std::move(value))) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 写属性 ") + name + " 失败";
        return false;
    }
    return true;
}

// 删除属性。★ false 覆盖两种情况：删除抛错（<0）与"删不掉"（0，属性不可配置）。
// 「删不掉」也算失败 —— 沙箱的每一个删除都是**承重**的，⛔ 不能静默留下一个入口。
bool deleteProperty(JSContext* ctx, JSValueConst obj, const char* name, std::string* err) {
    const JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 无法创建属性名 ") + name;
        return false;
    }
    const int rc = JS_DeleteProperty(ctx, obj, atom, 0);
    JS_FreeAtom(ctx, atom);
    if (rc < 0) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 删除属性 ") + name + " 抛错";
        return false;
    }
    if (rc == 0) {
        if (err != nullptr) *err = std::string("quickjs: 属性 ") + name + " 删不掉（沙箱安装失败）";
        return false;
    }
    return true;
}

// 静态 C trampoline 注册（⛔ 不用 JS_NewCFunctionData 塞 std::function：那会把 C++ 生命周期
// 带进引擎的 func_data）。函数体从 `JS_GetContextOpaque` 拿 Impl。
bool setFunction(JSContext* ctx, JSValueConst obj, const char* name, JSCFunction* fn, int length,
                 std::string* err) {
    Value value(ctx, JS_NewCFunction(ctx, fn, name, length));
    if (value.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 创建函数 ") + name + " 失败";
        return false;
    }
    return setProperty(ctx, obj, name, std::move(value), err);
}

// =======================================================================================
// 沙箱安装（context §2.3 / §5）
// =======================================================================================
bool installSandbox(Impl& impl, std::string* err) {
    JSContext* ctx = impl.ctx;
    Value global = qjs::getGlobalObject(ctx);
    if (global.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 取 globalThis 失败";
        return false;
    }
    bool ok = true;
    Value function_ctor = qjs::getProperty(ctx, global.raw(), "Function");
    Value function_proto = Value::undefined(ctx);
    if (function_ctor.isException()) {
        qjs::clearException(ctx);
        ok = false;
        if (err != nullptr) *err = "quickjs: 取 Function 失败（沙箱安装失败）";
    } else if (function_ctor.isObject()) {
        function_proto = qjs::getProperty(ctx, function_ctor.raw(), "prototype");
        if (function_proto.isException()) {
            qjs::clearException(ctx);
            function_proto = Value::undefined(ctx);
        }
        if (!function_proto.isObject()) {
            ok = false;
            if (err != nullptr) *err = "quickjs: 取 Function.prototype 失败（沙箱安装失败）";
        }
    } else {
        ok = false;
        if (err != nullptr) *err = "quickjs: BaseObjects 没有装 Function（沙箱安装失败）";
    }
    if (ok) {
        // ★ 只删 globalThis.Function 不够：`.constructor` 仍能拿到同一个构造器（文件头 §1.3）。
        //   变异条目 `ui-script-quickjs-fn-ctor` 就施加在这一行（删掉它 ⇒ 测试红）。
        if (!deleteProperty(ctx, function_proto.raw(), "constructor", err)) ok = false;
    }
    if (ok) ok = deleteProperty(ctx, global.raw(), "Function", err);
    if (ok) ok = deleteProperty(ctx, global.raw(), "eval", err);
    if (ok) {
        Value math = qjs::getProperty(ctx, global.raw(), "Math");
        if (math.isException()) {
            qjs::clearException(ctx);
            ok = false;
            if (err != nullptr) *err = "quickjs: 取 Math 失败（沙箱安装失败）";
        } else if (!math.isObject()) {
            ok = false;
            if (err != nullptr) *err = "quickjs: BaseObjects 没有装 Math（沙箱安装失败）";
        } else {
            ok = deleteProperty(ctx, math.raw(), "random", err);
        }
    }
    return ok;
}

// =======================================================================================
// ui.* 的参数解析（context §4）
// =======================================================================================
// `#RRGGBB` / `#RRGGBBAA`；其他 ⇒ false（调用方转 TypeError）。undefined ⇒ 默认色。
bool parseColor(JSContext* ctx, JSValueConst v, const Color& dflt, Color* out, std::string* why) {
    if (JS_IsUndefined(v)) {
        *out = dflt;
        return true;
    }
    if (!JS_IsString(v)) {
        *why = "颜色必须是 '#RRGGBB' / '#RRGGBBAA' 字符串";
        return false;
    }
    const std::string text = toUtf8(ctx, v);
    if (text.size() != 7 && text.size() != 9) {
        *why = "颜色必须是 '#RRGGBB' / '#RRGGBBAA'（含 # 共 7 或 9 字符）";
        return false;
    }
    if (text[0] != '#') {
        *why = "颜色必须以 # 开头";
        return false;
    }
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    int bytes[4] = {0, 0, 0, 255};
    for (int i = 0; i < static_cast<int>(text.size() / 2); ++i) {
        const int hi = hex(text[1 + static_cast<std::size_t>(i) * 2]);
        const int lo = hex(text[2 + static_cast<std::size_t>(i) * 2]);
        if (hi < 0 || lo < 0) {
            *why = "颜色里有非十六进制字符";
            return false;
        }
        bytes[i] = (hi << 4) | lo;
    }
    *out = Color{static_cast<std::uint8_t>(bytes[0]), static_cast<std::uint8_t>(bytes[1]),
                 static_cast<std::uint8_t>(bytes[2]), static_cast<std::uint8_t>(bytes[3])};
    return true;
}

// 读一个整数属性：undefined ⇒ required ? 失败 : 默认值；非数字 / 非有限 ⇒ 失败。
// ★ 非有限必须显式拒绝：`JS_ToInt32(NaN) == 0`（ECMAScript ToInt32 的定义），静默变 0 是错。
bool readInt32(JSContext* ctx, JSValueConst obj, const char* name, bool required, std::int32_t dflt,
               std::int32_t* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        if (required) {
            *why = std::string(name) + " 缺失（必须是数字）";
            return false;
        }
        *out = dflt;
        return true;
    }
    if (!v.isNumber()) {
        *why = std::string(name) + " 必须是数字";
        return false;
    }
    double d = 0.0;
    if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 必须是有限数字";
        return false;
    }
    std::int32_t i = 0;
    if (!qjs::toInt32(ctx, v.raw(), &i)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成 32 位整数";
        return false;
    }
    *out = i;
    return true;
}

bool readBool(JSContext* ctx, JSValueConst obj, const char* name, bool dflt, bool* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        *out = dflt;
        return true;
    }
    if (!qjs::toBool(ctx, v.raw(), out)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成布尔";
        return false;
    }
    return true;
}

bool readText(JSContext* ctx, JSValueConst obj, const char* name, std::string* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        *why = std::string(name) + " 缺失（必须能转成 UTF-8 字符串）";
        return false;
    }
    if (!qjs::toString(ctx, v.raw(), out)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成 UTF-8 字符串";
        return false;
    }
    return true;
}

// 可选文本（`ui.rect` 的 `key`）：缺省 / `undefined` ⇒ 空串（= 不可命中）；其余同 `readText`。
bool readOptionalText(JSContext* ctx, JSValueConst obj, const char* name, std::string* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined() || v.isNull()) {
        out->clear();
        return true;
    }
    if (!qjs::toString(ctx, v.raw(), out)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成 UTF-8 字符串";
        return false;
    }
    return true;
}

// =======================================================================================
// 宿主函数：ui.rect / ui.text / ui.measure（三个 static C trampoline，全部在边界上 catch(...)）
// =======================================================================================
JSValue jsUiRect(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->builder == nullptr) {
            return JS_ThrowTypeError(ctx, "ui.rect: 只能在 render() 内调用");
        }
        if (argc < 1 || !JS_IsObject(argv[0])) {
            return JS_ThrowTypeError(ctx, "ui.rect: 参数必须是一个对象");
        }
        const JSValueConst arg = argv[0];
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t w = 0;
        std::int32_t h = 0;
        std::int32_t z = 0;
        Color fill;
        std::string key;
        std::string why;
        bool ok = readInt32(ctx, arg, "x", true, 0, &x, &why);
        if (ok) ok = readInt32(ctx, arg, "y", true, 0, &y, &why);
        if (ok) ok = readInt32(ctx, arg, "w", true, 0, &w, &why);
        if (ok) ok = readInt32(ctx, arg, "h", true, 0, &h, &why);
        if (ok) ok = readInt32(ctx, arg, "z", false, 0, &z, &why);
        // ★ 命中键（切片 2 后半）：缺省 = 空 = 不可命中。字符串原样进 Element.key，命中区 =
        //   本元素 resolved rect（`ui/hit.h`）。⛔ 这里不做按钮：外观 / 状态在 `scripts/ui/kit.js`。
        if (ok) ok = readOptionalText(ctx, arg, "key", &key, &why);
        if (ok) {
            Value fill_v = qjs::getProperty(ctx, arg, "fill");
            if (fill_v.isException()) {
                qjs::clearException(ctx);
                why = "fill 读取失败";
                ok = false;
            } else {
                ok = parseColor(ctx, fill_v.raw(), Color{0, 0, 0, 255}, &fill, &why);
            }
        }
        if (!ok) return JS_ThrowTypeError(ctx, "ui.rect: %s", why.c_str());
        Element& element = impl->builder->rect(x, y, w, h, fill, z);
        element.key = std::move(key);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ui.rect: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsUiText(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->builder == nullptr) {
            return JS_ThrowTypeError(ctx, "ui.text: 只能在 render() 内调用");
        }
        if (argc < 1 || !JS_IsObject(argv[0])) {
            return JS_ThrowTypeError(ctx, "ui.text: 参数必须是一个对象");
        }
        const JSValueConst arg = argv[0];
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t size = 16;
        std::int32_t z = 0;
        bool bold = false;
        std::string text;
        Color color;
        std::string why;
        bool ok = readInt32(ctx, arg, "x", true, 0, &x, &why);
        if (ok) ok = readInt32(ctx, arg, "y", true, 0, &y, &why);
        if (ok) ok = readText(ctx, arg, "text", &text, &why);
        if (ok) ok = readInt32(ctx, arg, "size", false, 16, &size, &why);
        if (ok) ok = readInt32(ctx, arg, "z", false, 0, &z, &why);
        if (ok) ok = readBool(ctx, arg, "bold", false, &bold, &why);
        if (ok) {
            Value color_v = qjs::getProperty(ctx, arg, "color");
            if (color_v.isException()) {
                qjs::clearException(ctx);
                why = "color 读取失败";
                ok = false;
            } else {
                ok = parseColor(ctx, color_v.raw(), Color{255, 255, 255, 255}, &color, &why);
            }
        }
        if (!ok) return JS_ThrowTypeError(ctx, "ui.text: %s", why.c_str());
        impl->builder->text(x, y, std::move(text), size, color, bold, z);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ui.text: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsUiMeasure(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr) {
            return JS_ThrowTypeError(ctx, "ui.measure: 宿主未初始化");
        }
        if (impl->font == nullptr) {
            // context §4：font == nullptr ⇒ TypeError（⛔ 不返回 0 尺寸冒充可用）。
            return JS_ThrowTypeError(ctx, "ui.measure: 宿主字体不可用（font == nullptr）");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "ui.measure: 需要 (text, size)");
        if (!JS_IsString(argv[0])) return JS_ThrowTypeError(ctx, "ui.measure: text 必须是字符串");
        if (!JS_IsNumber(argv[1])) return JS_ThrowTypeError(ctx, "ui.measure: size 必须是数字");
        std::string text;
        if (!qjs::toString(ctx, argv[0], &text)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ui.measure: text 无法转成 UTF-8 字符串");
        }
        double size_d = 0.0;
        if (!qjs::toDouble(ctx, argv[1], &size_d) || !std::isfinite(size_d)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ui.measure: size 必须是有限数字");
        }
        std::int32_t size = 0;
        if (!qjs::toInt32(ctx, argv[1], &size)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ui.measure: size 无法转成 32 位整数");
        }
        if (size <= 0) return JS_ThrowTypeError(ctx, "ui.measure: size 必须为正（参考像素）");
        int w = 0;
        int h = 0;
        std::string merr;
        if (!measureText(text, size, false, *impl->font, &w, &h, &merr)) {
            return JS_ThrowTypeError(ctx, "ui.measure: 宿主字体度量失败：%s", merr.c_str());
        }
        Value out = qjs::newObject(ctx);
        if (out.isException()) return JS_EXCEPTION;
        if (!qjs::setProperty(ctx, out.raw(), "w", qjs::newInt32(ctx, w)) ||
            !qjs::setProperty(ctx, out.raw(), "h", qjs::newInt32(ctx, h))) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ui.measure: 结果对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ui.measure: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// game.* 的 getter（context §4）：读数由 render 的 readings 当帧注入，getter 读 Impl::current。
// ★ 只在 render 期间有值；不可用 ⇒ undefined（⛔ 不编 0）；mouse / worst 每次调用新建对象。
// =======================================================================================
// ★ D2：经典回退 HUD 的 `host.config` getter（定义在 config 一节；这里先前置声明 ——
//   `installHostApi` 比它先用）。
JSValue jsHostConfig(JSContext*, JSValueConst, int, JSValueConst*);

enum class GameProp : int {
    Frame = 0,
    Fps = 1,
    Mouse = 2,
    Script = 3,
    Worst = 4,
    Click = 5,
    Hover = 6,
    Active = 7,
    // ★ D4（2026-11-25）：F9 的**单调按下计数**（无源 ⇒ undefined；⛔ 不编 0）。
    OverlayKeySeq = 8,
};

// ★ C2b-2：三键电平的 `{left,right,middle}` **唯一**装配点（经典 `game.mouse` 与 RenderCtx 的
//   `game.mouse()` 共用）。`mouse_buttons_ok == false` ⇒ **不安装**这个键（⛔ 不编 false：
//   "松开"与"没有源"必须是两件事；d.ts 的 `buttons?` 就是这条）。
bool setMouseButtons(JSContext* ctx, JSValueConst obj, const UiFrameReadings& r) {
    if (!r.mouse_buttons_ok) return true;
    Value buttons = qjs::newObject(ctx);
    if (buttons.isException()) {
        qjs::clearException(ctx);
        return false;
    }
    if (!qjs::setProperty(ctx, buttons.raw(), "left", qjs::newBool(ctx, r.mouse_left)) ||
        !qjs::setProperty(ctx, buttons.raw(), "right", qjs::newBool(ctx, r.mouse_right)) ||
        !qjs::setProperty(ctx, buttons.raw(), "middle", qjs::newBool(ctx, r.mouse_middle))) {
        qjs::clearException(ctx);
        return false;
    }
    if (!qjs::setProperty(ctx, obj, "buttons", std::move(buttons))) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

Value makeMouseObject(JSContext* ctx, const UiFrameReadings& r) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!qjs::setProperty(ctx, obj.raw(), "x", qjs::newInt32(ctx, r.mouse_x)) ||
        !qjs::setProperty(ctx, obj.raw(), "y", qjs::newInt32(ctx, r.mouse_y))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    if (!setMouseButtons(ctx, obj.raw(), r)) return Value::exception(ctx);
    return obj;
}

// `game.click` 的**一次性**载荷 `{key,x,y}`（x/y = 抬起点，窗口像素）。
// ★ 一次性由**宿主**保证：每一帧的 `UiFrameReadings::click_ok` 只在这一帧为真（`takeClick`）。
//   本 getter 不缓存、不置空 —— 同一帧里读两次拿到的是同一份快照（两次都是新对象、值相同）。
Value makeClickObject(JSContext* ctx, const UiFrameReadings& r) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!qjs::setProperty(ctx, obj.raw(), "key", qjs::newString(ctx, r.click_key)) ||
        !qjs::setProperty(ctx, obj.raw(), "x", qjs::newInt32(ctx, r.click_x)) ||
        !qjs::setProperty(ctx, obj.raw(), "y", qjs::newInt32(ctx, r.click_y))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return obj;
}

Value makeWorstObject(JSContext* ctx, const UiFrameReadings& r) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!qjs::setProperty(ctx, obj.raw(), "wall_ms", qjs::newDouble(ctx, r.worst_wall_ms))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    // guest 未计时 ⇒ **没有** guest_ms 键（context §4）。
    if (r.worst_guest_ok &&
        !qjs::setProperty(ctx, obj.raw(), "guest_ms", qjs::newDouble(ctx, r.worst_guest_ms))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    if (!qjs::setProperty(ctx, obj.raw(), "shim_ms", qjs::newDouble(ctx, r.worst_shim_ms))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return obj;
}

// =======================================================================================
// `game.local_frames()`（E）：**方法**（不是 getter），返回活动帧数组（top-first）或 undefined。
// ★ 全对象**唯一**一个非 getter 的属性（报告「game.local_frames 的注册」）：宿主每帧不推表，
//   脚本**按需**查询；`JS_DefinePropertyValueStr(..., 0)` ⇒ 不可写 / 不可枚举 / 不可配置
//   （strict 下赋值 ⇒ TypeError）。
// ★ 取不到的口径：`frames == nullptr` / 宿主 `err` 非空 / 空表 ⇒ **undefined**
//   （⛔ 不编 0 / 空对象 / 空数组冒充读数）。字段 = 报告的最小版：slot / script_id / parent /
//   script / name_degraded / top / **pos（切片 3：只有 top 帧有，其余没有这个键）**；
//   `script_id` / `parent` 是 **uint32 原值**（`0xFFFFFFFF` 打印成 `4294967295`，⛔ 不转成 -1）。
// =======================================================================================
Value newArray(JSContext* ctx) { return Value(ctx, JS_NewArray(ctx)); }

// 数组元素赋值：`JS_SetPropertyUint32` 取得值所有权（与 qjs::setProperty 的契约一致）。
bool setElement(JSContext* ctx, JSValueConst arr, std::uint32_t index, Value value) {
    return JS_SetPropertyUint32(ctx, arr, index, value.take()) >= 0;
}

bool setFrameProperty(JSContext* ctx, JSValueConst obj, const char* name, Value value) {
    if (!qjs::setProperty(ctx, obj, name, std::move(value))) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

Value makeFrameObject(JSContext* ctx, const UiFrameInfo& frame) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    // ★ uint32 原值 ⇒ 用 int64（`newInt32` 会把 0xFFFFFFFF 变成 -1，那是另一条口径）。
    if (!setFrameProperty(ctx, obj.raw(), "slot", qjs::newInt64(ctx, static_cast<std::int64_t>(frame.slot))) ||
        !setFrameProperty(ctx, obj.raw(), "script_id",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(frame.script_id))) ||
        !setFrameProperty(ctx, obj.raw(), "parent", qjs::newInt64(ctx, static_cast<std::int64_t>(frame.parent))) ||
        !setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, frame.script)) ||
        !setFrameProperty(ctx, obj.raw(), "name_degraded", qjs::newBool(ctx, frame.name_degraded)) ||
        !setFrameProperty(ctx, obj.raw(), "top", qjs::newBool(ctx, frame.top))) {
        return Value::exception(ctx);
    }
    // ★ 位置读数（切片 3）：**只有宿主给了值**（top 帧且门都成立）才设 `pos` 键；否则**不设键**
    //   ⇒ 脚本侧 `undefined`（⛔ 不编 0 / 不拿 frames[0] 冒充）。普通数据属性（与 slot / script_id
    //   同形：可写、不是 getter —— 这一版不要求只读）。
    if (frame.pos_ok &&
        !setFrameProperty(ctx, obj.raw(), "pos", qjs::newInt64(ctx, static_cast<std::int64_t>(frame.pos)))) {
        return Value::exception(ctx);
    }
    return obj;
}

JSValue jsGameLocalFrames(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        // 只在 render 期间有值（`impl->current` 由 render 复位 ⇒ 这里不需要第二个"复位"字段）。
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        const UiFrameReadings& r = *impl->current;
        if (r.frames == nullptr) return JS_UNDEFINED;
        std::string frame_err;
        const std::vector<UiFrameInfo> frames = r.frames->localFrames(&frame_err);
        if (!frame_err.empty() || frames.empty()) return JS_UNDEFINED;
        Value arr = newArray(ctx);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.local_frames: 分配数组失败");
        }
        for (std::size_t i = 0; i < frames.size(); ++i) {
            Value item = makeFrameObject(ctx, frames[i]);
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "game.local_frames: 写帧对象失败");
            }
            if (!setElement(ctx, arr.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "game.local_frames: 写数组元素失败");
            }
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game.local_frames: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// 渲染元素 / 原始 facts 的 JS 形状（Phase 1；`UiFrameReadings::render` 的唯一消费点）
//
// ★ 口径与 `game.local_frames()` 相同：没有源（`render == nullptr`）/ 宿主报 err ⇒ **`undefined`**，
//   ⛔ 不编空数组冒充"这一帧没有元素"。
// ★ `RenderCtx` 仍**四成员**：`render` / `draws` 都是 `ctx.game` 的**方法**（不进顶层键）。
// ★ 坐标 = UI 参考系（`ctx.draw` 的 1280×720）；宿主按后缓冲尺寸换算过。
// =======================================================================================
Value makeRenderRect(JSContext* ctx, const ui::UiRenderRect& r) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!setFrameProperty(ctx, obj.raw(), "x", qjs::newInt32(ctx, r.x)) ||
        !setFrameProperty(ctx, obj.raw(), "y", qjs::newInt32(ctx, r.y)) ||
        !setFrameProperty(ctx, obj.raw(), "w", qjs::newInt32(ctx, r.w)) ||
        !setFrameProperty(ctx, obj.raw(), "h", qjs::newInt32(ctx, r.h))) {
        return Value::exception(ctx);
    }
    return obj;
}

Value makeRenderSource(JSContext* ctx, const ui::UiRenderTextureSource& src) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    const char* kind = "unknown";
    if (src.kind == 1) kind = "alf";
    else if (src.kind == 2) kind = "file";
    if (!setFrameProperty(ctx, obj.raw(), "kind", qjs::newString(ctx, kind)) ||
        !setFrameProperty(ctx, obj.raw(), "id", qjs::newInt64(ctx, static_cast<std::int64_t>(src.id)))) {
        return Value::exception(ctx);
    }
    return obj;
}

Value makeRenderPart(JSContext* ctx, const ui::UiRenderPart& part) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    Value screen = makeRenderRect(ctx, part.screen);
    if (screen.isException()) return screen;
    if (!setFrameProperty(ctx, obj.raw(), "screen", std::move(screen)) ||
        !setFrameProperty(ctx, obj.raw(), "srcX", qjs::newInt32(ctx, part.src_x)) ||
        !setFrameProperty(ctx, obj.raw(), "srcY", qjs::newInt32(ctx, part.src_y)) ||
        !setFrameProperty(ctx, obj.raw(), "srcW", qjs::newInt32(ctx, part.src_w)) ||
        !setFrameProperty(ctx, obj.raw(), "srcH", qjs::newInt32(ctx, part.src_h))) {
        return Value::exception(ctx);
    }
    return obj;
}

Value makeRenderPresent(JSContext* ctx, const ui::UiRenderPresent& p) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    Value screen = makeRenderRect(ctx, p.screen);
    if (screen.isException()) return screen;
    if (!setFrameProperty(ctx, obj.raw(), "screen", std::move(screen)) ||
        !setFrameProperty(ctx, obj.raw(), "srcX", qjs::newInt32(ctx, p.src_x)) ||
        !setFrameProperty(ctx, obj.raw(), "srcY", qjs::newInt32(ctx, p.src_y)) ||
        !setFrameProperty(ctx, obj.raw(), "srcW", qjs::newInt32(ctx, p.src_w)) ||
        !setFrameProperty(ctx, obj.raw(), "srcH", qjs::newInt32(ctx, p.src_h)) ||
        !setFrameProperty(ctx, obj.raw(), "srcDeltaX", qjs::newInt32(ctx, p.src_delta_x)) ||
        !setFrameProperty(ctx, obj.raw(), "srcDeltaY", qjs::newInt32(ctx, p.src_delta_y)) ||
        !setFrameProperty(ctx, obj.raw(), "visible", qjs::newBool(ctx, p.visible)) ||
        !setFrameProperty(ctx, obj.raw(), "drawOrder",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(p.draw_order))) ||
        !setFrameProperty(ctx, obj.raw(), "occurrences",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(p.occurrences)))) {
        return Value::exception(ctx);
    }
    Value parts = newArray(ctx);
    if (parts.isException()) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    for (std::size_t i = 0; i < p.parts.size(); ++i) {
        Value item = makeRenderPart(ctx, p.parts[i]);
        if (item.isException()) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
        if (!setElement(ctx, parts.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
    }
    if (!setFrameProperty(ctx, obj.raw(), "parts", std::move(parts))) return Value::exception(ctx);
    return obj;
}

Value makeRenderElement(JSContext* ctx, const ui::UiRenderElement& el) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!setFrameProperty(ctx, obj.raw(), "key", qjs::newInt64(ctx, el.key)) ||
        !setFrameProperty(ctx, obj.raw(), "table", qjs::newString(ctx, ui::uiRenderTableName(el.table))) ||
        !setFrameProperty(ctx, obj.raw(), "epoch",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(el.epoch))) ||
        !setFrameProperty(ctx, obj.raw(), "kind", qjs::newString(ctx, ui::uiRenderKindName(el.kind))) ||
        !setFrameProperty(ctx, obj.raw(), "opcode",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(el.opcode))) ||
        !setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, el.script)) ||
        !setFrameProperty(ctx, obj.raw(), "pos", qjs::newInt64(ctx, static_cast<std::int64_t>(el.pos))) ||
        !setFrameProperty(ctx, obj.raw(), "seenFrame",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(el.seen_frame))) ||
        !setFrameProperty(ctx, obj.raw(), "join", qjs::newString(ctx, ui::uiRenderJoinName(el.join)))) {
        return Value::exception(ctx);
    }
    if (el.has_texture) {
        if (!setFrameProperty(ctx, obj.raw(), "textureId",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(el.texture_id))) ||
            !setFrameProperty(ctx, obj.raw(), "textureGen",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(el.texture_gen)))) {
            return Value::exception(ctx);
        }
    }
    if (el.source.present) {
        Value source = makeRenderSource(ctx, el.source);
        if (source.isException()) return source;
        if (!setFrameProperty(ctx, obj.raw(), "source", std::move(source))) return Value::exception(ctx);
    }
    if (el.kind == ui::UiRenderKind::Sprite) {
        Value src = makeRenderRect(ctx, el.src);
        if (src.isException()) return src;
        Value dst = qjs::newObject(ctx);
        if (dst.isException()) return dst;
        if (!setFrameProperty(ctx, dst.raw(), "x", qjs::newInt32(ctx, el.dst_x)) ||
            !setFrameProperty(ctx, dst.raw(), "y", qjs::newInt32(ctx, el.dst_y))) {
            return Value::exception(ctx);
        }
        if (!setFrameProperty(ctx, obj.raw(), "src", std::move(src)) ||
            !setFrameProperty(ctx, obj.raw(), "dst", std::move(dst)) ||
            !setFrameProperty(ctx, obj.raw(), "width", qjs::newInt32(ctx, el.width)) ||
            !setFrameProperty(ctx, obj.raw(), "height", qjs::newInt32(ctx, el.height))) {
            return Value::exception(ctx);
        }
    }
    if (el.has_color && !setFrameProperty(ctx, obj.raw(), "color",
                                          qjs::newInt32(ctx, static_cast<std::int32_t>(el.color)))) {
        return Value::exception(ctx);
    }
    if (!el.tag.empty() && !setFrameProperty(ctx, obj.raw(), "tag", qjs::newString(ctx, el.tag))) {
        return Value::exception(ctx);
    }
    if (el.present.present) {
        Value present = makeRenderPresent(ctx, el.present);
        if (present.isException()) return present;
        if (!setFrameProperty(ctx, obj.raw(), "present", std::move(present))) {
            return Value::exception(ctx);
        }
    }
    return obj;
}

Value makeRenderFact(JSContext* ctx, const ui::UiRenderFact& f) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!setFrameProperty(ctx, obj.raw(), "kind", qjs::newString(ctx, ui::uiRenderKindName(f.kind))) ||
        !setFrameProperty(ctx, obj.raw(), "texture",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(f.texture_serial))) ||
        !setFrameProperty(ctx, obj.raw(), "x", qjs::newInt32(ctx, f.screen.x)) ||
        !setFrameProperty(ctx, obj.raw(), "y", qjs::newInt32(ctx, f.screen.y)) ||
        !setFrameProperty(ctx, obj.raw(), "w", qjs::newInt32(ctx, f.screen.w)) ||
        !setFrameProperty(ctx, obj.raw(), "h", qjs::newInt32(ctx, f.screen.h)) ||
        !setFrameProperty(ctx, obj.raw(), "srcX", qjs::newInt32(ctx, f.src_x)) ||
        !setFrameProperty(ctx, obj.raw(), "srcY", qjs::newInt32(ctx, f.src_y)) ||
        !setFrameProperty(ctx, obj.raw(), "srcW", qjs::newInt32(ctx, f.src_w)) ||
        !setFrameProperty(ctx, obj.raw(), "srcH", qjs::newInt32(ctx, f.src_h)) ||
        !setFrameProperty(ctx, obj.raw(), "visible", qjs::newBool(ctx, f.visible)) ||
        !setFrameProperty(ctx, obj.raw(), "drawOrder",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(f.draw_order))) ||
        !setFrameProperty(ctx, obj.raw(), "color",
                          qjs::newInt32(ctx, static_cast<std::int32_t>(f.color))) ||
        !setFrameProperty(ctx, obj.raw(), "textureWidth",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(f.texture_width))) ||
        !setFrameProperty(ctx, obj.raw(), "textureHeight",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(f.texture_height)))) {
        return Value::exception(ctx);
    }
    if (f.has_texture_id &&
        !setFrameProperty(ctx, obj.raw(), "textureId",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(f.texture_id)))) {
        return Value::exception(ctx);
    }
    if (f.has_element &&
        !setFrameProperty(ctx, obj.raw(), "elementKey", qjs::newInt64(ctx, f.element_key))) {
        return Value::exception(ctx);
    }
    return obj;
}

Value makeRenderContent(JSContext* ctx, const ui::UiRenderContent& c) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    const char* kind = "texture-text";
    switch (c.kind) {
        case ui::UiRenderContentKind::TextureText: kind = "texture-text"; break;
        case ui::UiRenderContentKind::TextureFill: kind = "texture-fill"; break;
        case ui::UiRenderContentKind::Clear: kind = "clear"; break;
        case ui::UiRenderContentKind::FrameStep: kind = "frame-step"; break;
        case ui::UiRenderContentKind::SetTarget: kind = "set-target"; break;
        case ui::UiRenderContentKind::TextureBind: kind = "texture-bind"; break;
        case ui::UiRenderContentKind::TextureRelease: kind = "texture-release"; break;
    }
    if (!setFrameProperty(ctx, obj.raw(), "kind", qjs::newString(ctx, kind)) ||
        !setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, c.script)) ||
        !setFrameProperty(ctx, obj.raw(), "pos", qjs::newInt64(ctx, static_cast<std::int64_t>(c.pos))) ||
        !setFrameProperty(ctx, obj.raw(), "frame",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(c.frame)))) {
        return Value::exception(ctx);
    }
    if (c.has_texture &&
        !setFrameProperty(ctx, obj.raw(), "textureId",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(c.texture_id)))) {
        return Value::exception(ctx);
    }
    if (c.has_color &&
        !setFrameProperty(ctx, obj.raw(), "color",
                          qjs::newInt32(ctx, static_cast<std::int32_t>(c.color)))) {
        return Value::exception(ctx);
    }
    if (c.has_text && !setFrameProperty(ctx, obj.raw(), "text", qjs::newString(ctx, c.text))) {
        return Value::exception(ctx);
    }
    return obj;
}

// 把 `UiRenderSnapshot` 转成 d.ts 的 `RenderSnapshot`（facts / content / unmatched 按 query）。
Value makeRenderSnapshot(JSContext* ctx, const ui::UiRenderSnapshot& snap, bool with_facts) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    Value geometry = qjs::newObject(ctx);
    if (geometry.isException()) return geometry;
    if (!setFrameProperty(ctx, geometry.raw(), "sourceW", qjs::newInt32(ctx, snap.geometry.source_w)) ||
        !setFrameProperty(ctx, geometry.raw(), "sourceH", qjs::newInt32(ctx, snap.geometry.source_h)) ||
        !setFrameProperty(ctx, geometry.raw(), "refW", qjs::newInt32(ctx, snap.geometry.ref_w)) ||
        !setFrameProperty(ctx, geometry.raw(), "refH", qjs::newInt32(ctx, snap.geometry.ref_h)) ||
        !setFrameProperty(ctx, obj.raw(), "ok", qjs::newBool(ctx, snap.ok)) ||
        !setFrameProperty(ctx, obj.raw(), "frame",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(snap.frame))) ||
        !setFrameProperty(ctx, obj.raw(), "generation",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(snap.generation))) ||
        !setFrameProperty(ctx, obj.raw(), "drawSerial",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(snap.draw_serial))) ||
        !setFrameProperty(ctx, obj.raw(), "stale", qjs::newBool(ctx, snap.stale)) ||
        !setFrameProperty(ctx, obj.raw(), "epoch",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(snap.epoch))) ||
        !setFrameProperty(ctx, obj.raw(), "geometry", std::move(geometry))) {
        return Value::exception(ctx);
    }
    Value elements = newArray(ctx);
    if (elements.isException()) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    for (std::size_t i = 0; i < snap.elements.size(); ++i) {
        Value item = makeRenderElement(ctx, snap.elements[i]);
        if (item.isException()) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
        if (!setElement(ctx, elements.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
    }
    if (!setFrameProperty(ctx, obj.raw(), "elements", std::move(elements))) {
        return Value::exception(ctx);
    }
    if (with_facts) {
        Value facts = newArray(ctx);
        if (facts.isException()) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
        for (std::size_t i = 0; i < snap.facts.size(); ++i) {
            Value item = makeRenderFact(ctx, snap.facts[i]);
            if (item.isException()) {
                qjs::clearException(ctx);
                return Value::exception(ctx);
            }
            if (!setElement(ctx, facts.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                qjs::clearException(ctx);
                return Value::exception(ctx);
            }
        }
        if (!setFrameProperty(ctx, obj.raw(), "facts", std::move(facts))) return Value::exception(ctx);
    }
    if (!snap.content.empty()) {
        Value content = newArray(ctx);
        if (content.isException()) {
            qjs::clearException(ctx);
            return Value::exception(ctx);
        }
        for (std::size_t i = 0; i < snap.content.size(); ++i) {
            Value item = makeRenderContent(ctx, snap.content[i]);
            if (item.isException()) {
                qjs::clearException(ctx);
                return Value::exception(ctx);
            }
            if (!setElement(ctx, content.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                qjs::clearException(ctx);
                return Value::exception(ctx);
            }
        }
        if (!setFrameProperty(ctx, obj.raw(), "content", std::move(content))) {
            return Value::exception(ctx);
        }
    }
    if (!snap.script.empty() &&
        !setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, snap.script))) {
        return Value::exception(ctx);
    }
    if (!setFrameProperty(ctx, obj.raw(), "unmatched",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(snap.unmatched)))) {
        return Value::exception(ctx);
    }
    return obj;
}

bool renderKindFromString(const std::string& name, ui::UiRenderKind* out) {
    if (name == "sprite") *out = ui::UiRenderKind::Sprite;
    else if (name == "mesh") *out = ui::UiRenderKind::Mesh;
    else if (name == "text") *out = ui::UiRenderKind::Text;
    else if (name == "fill") *out = ui::UiRenderKind::Fill;
    else if (name == "movie") *out = ui::UiRenderKind::Movie;
    else if (name == "unknown") *out = ui::UiRenderKind::Unknown;
    else return false;
    return true;
}

// 解析 `game.render(query?)`（d.ts `RenderQuery`）。未知字段忽略（与既有 cdef 风格一致）；
// 已知字段类型错 ⇒ TypeError（不静默）。
bool parseRenderQuery(JSContext* ctx, int argc, JSValueConst* argv, ui::UiRenderQuery* q,
                      std::string* err) {
    if (argc < 1) return true;
    Value query_v(ctx, JS_DupValue(ctx, argv[0]));
    if (query_v.isUndefined() || query_v.isNull()) return true;
    if (!query_v.isObject()) {
        if (err != nullptr) *err = "game.render: query 必须是对象";
        return false;
    }
    const JSValueConst query = query_v.raw();
    auto readBool = [&](const char* name, bool* out) -> bool {
        Value v = qjs::getProperty(ctx, query, name);
        if (v.isException()) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: 读取 ") + name + " 失败";
            return false;
        }
        if (v.isUndefined()) return true;
        bool b = false;
        if (!qjs::toBool(ctx, v.raw(), &b)) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: ") + name + " 必须是布尔";
            return false;
        }
        *out = b;
        return true;
    };
    Value kind_v = qjs::getProperty(ctx, query, "kind");
    if (kind_v.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "game.render: 读取 kind 失败";
        return false;
    }
    if (!kind_v.isUndefined() && !kind_v.isNull()) {
        q->kind_mask = 0;
        auto addKind = [&](const std::string& name) -> bool {
            ui::UiRenderKind kind = ui::UiRenderKind::Unknown;
            if (!renderKindFromString(name, &kind)) {
                if (err != nullptr) *err = "game.render: 未知 kind: " + name;
                return false;
            }
            q->kind_mask |= (1u << static_cast<std::uint32_t>(kind));
            return true;
        };
        if (JS_IsArray(kind_v.raw())) {
            Value len_v = qjs::getProperty(ctx, kind_v.raw(), "length");
            std::uint32_t len = 0;
            if (len_v.isException() || !qjs::toUint32(ctx, len_v.raw(), &len)) {
                qjs::clearException(ctx);
                if (err != nullptr) *err = "game.render: kind 数组的 length 无效";
                return false;
            }
            for (std::uint32_t i = 0; i < len; ++i) {
                Value item(ctx, JS_GetPropertyUint32(ctx, kind_v.raw(), i));
                std::string name;
                if (item.isException() || !qjs::toString(ctx, item.raw(), &name)) {
                    qjs::clearException(ctx);
                    if (err != nullptr) *err = "game.render: kind 数组元素必须是字符串";
                    return false;
                }
                if (!addKind(name)) return false;
            }
        } else {
            std::string name;
            if (!qjs::toString(ctx, kind_v.raw(), &name)) {
                qjs::clearException(ctx);
                if (err != nullptr) *err = "game.render: kind 必须是字符串或字符串数组";
                return false;
            }
            if (!addKind(name)) return false;
        }
    }
    auto readString = [&](const char* name, std::string* out) -> bool {
        Value v = qjs::getProperty(ctx, query, name);
        if (v.isException()) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: 读取 ") + name + " 失败";
            return false;
        }
        if (v.isUndefined()) return true;
        if (!qjs::toString(ctx, v.raw(), out)) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: ") + name + " 必须是字符串";
            return false;
        }
        return true;
    };
    if (!readString("script", &q->script) || !readString("tag", &q->tag)) return false;
    auto readU32 = [&](const char* name, bool* has, std::uint32_t* out) -> bool {
        Value v = qjs::getProperty(ctx, query, name);
        if (v.isException()) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: 读取 ") + name + " 失败";
            return false;
        }
        if (v.isUndefined()) return true;
        double d = 0.0;
        if (!qjs::toDouble(ctx, v.raw(), &d)) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = std::string("game.render: ") + name + " 必须是数字";
            return false;
        }
        *has = true;
        *out = static_cast<std::uint32_t>(static_cast<std::int64_t>(d));
        return true;
    };
    if (!readU32("pos", &q->has_pos, &q->pos)) return false;
    // key 是 int64（绘制键有符号）。
    {
        Value v = qjs::getProperty(ctx, query, "key");
        if (v.isException()) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = "game.render: 读取 key 失败";
            return false;
        }
        if (!v.isUndefined()) {
            double d = 0.0;
            if (!qjs::toDouble(ctx, v.raw(), &d)) {
                qjs::clearException(ctx);
                if (err != nullptr) *err = "game.render: key 必须是数字";
                return false;
            }
            q->has_key = true;
            q->key = static_cast<std::int64_t>(d);
        }
    }
    bool visible_any = true;
    bool presented_any = true;
    if (!readBool("visible", &visible_any) || !readBool("presented", &presented_any)) return false;
    Value visible_v = qjs::getProperty(ctx, query, "visible");
    Value presented_v = qjs::getProperty(ctx, query, "presented");
    q->visible = visible_v.isUndefined() ? 2 : (visible_any ? 1 : 0);
    q->presented = presented_v.isUndefined() ? 2 : (presented_any ? 1 : 0);
    if (!readBool("includeContent", &q->include_content) ||
        !readBool("includeUnmatched", &q->include_unmatched) ||
        !readBool("includeFacts", &q->include_facts)) {
        return false;
    }
    {
        Value v = qjs::getProperty(ctx, query, "limit");
        if (v.isException()) {
            qjs::clearException(ctx);
            if (err != nullptr) *err = "game.render: 读取 limit 失败";
            return false;
        }
        if (!v.isUndefined()) {
            std::uint32_t n = 0;
            if (!qjs::toUint32(ctx, v.raw(), &n)) {
                qjs::clearException(ctx);
                if (err != nullptr) *err = "game.render: limit 必须是非负整数";
                return false;
            }
            q->limit = n;
        }
    }
    return true;
}

JSValue jsRenderGameRender(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        const UiFrameReadings& r = *impl->current;
        if (r.render == nullptr) return JS_UNDEFINED;
        ui::UiRenderQuery query;
        std::string query_err;
        if (!parseRenderQuery(ctx, argc, argv, &query, &query_err)) {
            return JS_ThrowTypeError(ctx, "%s", query_err.c_str());
        }
        ui::UiRenderSnapshot snap;
        std::string snap_err;
        if (!r.render->build(query, &snap, &snap_err)) return JS_UNDEFINED;
        Value obj = makeRenderSnapshot(ctx, snap, query.include_facts);
        if (obj.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.render: 写快照失败");
        }
        return obj.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game.render: 宿主异常（C++ exception at script boundary）");
    }
}

// `game.draws()`：本帧**原始 sprite 事实**（诊断 / 不需要 key 的插件）。
// ★ 形状 = `{ok,frame,generation,drawSerial,stale,facts}`；没有源 ⇒ `undefined`。
JSValue jsGameDraws(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        const UiFrameReadings& r = *impl->current;
        if (r.render == nullptr) return JS_UNDEFINED;
        ui::UiRenderQuery query;
        query.include_facts = true;
        query.include_unmatched = true;
        ui::UiRenderSnapshot snap;
        std::string snap_err;
        if (!r.render->build(query, &snap, &snap_err)) return JS_UNDEFINED;
        Value obj = qjs::newObject(ctx);
        if (obj.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.draws: 分配对象失败");
        }
        if (!setFrameProperty(ctx, obj.raw(), "ok", qjs::newBool(ctx, snap.ok)) ||
            !setFrameProperty(ctx, obj.raw(), "frame",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(snap.frame))) ||
            !setFrameProperty(ctx, obj.raw(), "generation",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(snap.generation))) ||
            !setFrameProperty(ctx, obj.raw(), "drawSerial",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(snap.draw_serial))) ||
            !setFrameProperty(ctx, obj.raw(), "stale", qjs::newBool(ctx, snap.stale))) {
            return JS_ThrowTypeError(ctx, "game.draws: 写快照字段失败");
        }
        Value facts = newArray(ctx);
        if (facts.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.draws: 分配 facts 数组失败");
        }
        for (std::size_t i = 0; i < snap.facts.size(); ++i) {
            Value item = makeRenderFact(ctx, snap.facts[i]);
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "game.draws: 写 fact 对象失败");
            }
            if (!setElement(ctx, facts.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "game.draws: 写 facts 元素失败");
            }
        }
        if (!setFrameProperty(ctx, obj.raw(), "facts", std::move(facts))) {
            return JS_ThrowTypeError(ctx, "game.draws: 写 facts 失败");
        }
        if (!setFrameProperty(ctx, obj.raw(), "unmatched",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(snap.unmatched)))) {
            return JS_ThrowTypeError(ctx, "game.draws: 写 unmatched 失败");
        }
        return obj.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game.draws: 宿主异常（C++ exception at script boundary）");
    }
}

// 全局 `game` 的 getter：返回持有的 game 对象（只读绑定；strict 下赋值 ⇒ TypeError）。
JSValue jsGameObject(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    const Impl* impl = implOf(ctx);
    if (impl == nullptr) return JS_UNDEFINED;
    return impl->game_obj.dup().take();
}

JSValue jsGameProperty(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/,
                       int magic) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        const UiFrameReadings& r = *impl->current;
        switch (static_cast<GameProp>(magic)) {
            case GameProp::Frame:
                return qjs::newInt64(ctx, static_cast<std::int64_t>(r.frame)).take();
            case GameProp::Fps:
                if (!r.fps_ok) return JS_UNDEFINED;
                return qjs::newDouble(ctx, r.fps).take();
            case GameProp::Mouse:
                if (!r.mouse_ok) return JS_UNDEFINED;
                return makeMouseObject(ctx, r).take();
            case GameProp::Script:
                // `script_ok && 非空`（context §4 的括号）——空载荷 ⇒ undefined，⛔ 不画空行。
                if (!r.script_ok || r.script.empty()) return JS_UNDEFINED;
                return qjs::newString(ctx, r.script).take();
            case GameProp::Worst:
                if (!r.worst_ok) return JS_UNDEFINED;
                return makeWorstObject(ctx, r).take();
            case GameProp::Click:
                // 一次性：宿主没交来 click 的这一帧 ⇒ undefined（⛔ 不编空对象）。
                if (!r.click_ok) return JS_UNDEFINED;
                return makeClickObject(ctx, r).take();
            case GameProp::Hover:
                // 只读 key：指针不在任何命中区上 ⇒ undefined（⛔ 不编空字符串）。
                if (r.hover_key.empty()) return JS_UNDEFINED;
                return qjs::newString(ctx, r.hover_key).take();
            case GameProp::Active:
                // 只读 key：当前被捕获的那个（没有捕获 ⇒ undefined）。
                if (r.active_key.empty()) return JS_UNDEFINED;
                return qjs::newString(ctx, r.active_key).take();
            case GameProp::OverlayKeySeq:
                // ★ D4：没有按键源（没有 WindowManager / headless）⇒ **缺键**（undefined），
                //   ⛔ 不编 0（"没按过"与"没有源"必须是两件事）。
                if (!r.overlay_key_ok) return JS_UNDEFINED;
                return qjs::newInt64(ctx, static_cast<std::int64_t>(r.overlay_key_seq)).take();
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// 宿主能力（切片 3）：`host.profileBegin(label)` / `host.profileEnd()`
// ★ 两层错误口径（与 `ui.*` 完全同构）：
//   - **用法错 ⇒ TypeError**（前缀 = 函数名 + 冒号）：不在 render 内 / label 不可转字符串 /
//     宿主没接线 / 宿主 C++ 异常；
//   - **领域失败 ⇒ 返回值**（不抛）：'已有一段开着' / '没有打开的窗口' / '剪贴板写失败' 都是
//     **用户可见的正常状态**（HUD 要显示"失败"并继续画）。抛异常会让 render 返回 false ⇒
//     叠层被**一枪**永久关掉（`present_sdl.cpp:disableOverlay`）。
// ★ 返回对象所有键**恒存在**：`{ok, error}` / `{ok, text, error}`（⛔ 不造 undefined 键）。
// ★ `host` 对象**恒存在**：缺接线是**调用时**的响亮错，而不是画 HUD 时的形状差异。
// =======================================================================================
Value makeProfileBeginResult(JSContext* ctx, bool ok, const std::string& error) {
    Value out = qjs::newObject(ctx);
    if (out.isException()) return out;
    if (!qjs::setProperty(ctx, out.raw(), "ok", qjs::newBool(ctx, ok)) ||
        !qjs::setProperty(ctx, out.raw(), "error", qjs::newString(ctx, error))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return out;
}

Value makeProfileEndResult(JSContext* ctx, bool ok, const std::string& text, const std::string& error) {
    Value out = qjs::newObject(ctx);
    if (out.isException()) return out;
    if (!qjs::setProperty(ctx, out.raw(), "ok", qjs::newBool(ctx, ok)) ||
        !qjs::setProperty(ctx, out.raw(), "text", qjs::newString(ctx, text)) ||
        !qjs::setProperty(ctx, out.raw(), "error", qjs::newString(ctx, error))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return out;
}

JSValue jsHostProfileBegin(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) {
            return JS_ThrowTypeError(ctx, "host.profileBegin: 只能在 render() 内调用");
        }
        const UiHostOps* ops = impl->current->host;
        if (ops == nullptr || ops->profile_begin == nullptr) {
            return JS_ThrowTypeError(ctx,
                                     "host.profileBegin: 宿主没有接 profile 桥（--plugin 叠层未接线 / 测试替身）");
        }
        if (argc < 1) {
            return JS_ThrowTypeError(ctx, "host.profileBegin: label 必须是可转成 UTF-8 的字符串");
        }
        std::string label;
        if (!qjs::toString(ctx, argv[0], &label)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "host.profileBegin: label 必须是可转成 UTF-8 的字符串");
        }
        std::string error;
        const bool ok = ops->profile_begin(ops->ctx, label.c_str(), &error);
        Value out = makeProfileBeginResult(ctx, ok, error);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "host.profileBegin: 结果对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "host.profileBegin: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsHostProfileEnd(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) {
            return JS_ThrowTypeError(ctx, "host.profileEnd: 只能在 render() 内调用");
        }
        const UiHostOps* ops = impl->current->host;
        if (ops == nullptr || ops->profile_end == nullptr) {
            return JS_ThrowTypeError(ctx, "host.profileEnd: 宿主没有接 profile 桥（--plugin 叠层未接线 / 测试替身）");
        }
        std::string text;
        std::string error;
        // ★ ok=false ⇒ 没有开着的窗口（text 留空）；ok=true + error 非空 ⇒ 窗口关了、文本在，
        //   但附带一步失败（剪贴板）—— 文本**不回滚**（需求单明文"INVALID 仍复制"）。
        const bool ok = ops->profile_end(ops->ctx, &text, &error);
        Value out = makeProfileEndResult(ctx, ok, ok ? text : std::string(), error);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "host.profileEnd: 结果对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "host.profileEnd: 宿主异常（C++ exception at script boundary）");
    }
}

// 在 obj 上装一个"只有 getter"的属性（⛔ 不用普通数据属性；strict 赋值 ⇒ TypeError）。
// `magic < 0` = 普通 4 参 trampoline（jsGameObject）；否则走 5 参 magic trampoline（jsGameProperty）。
bool defineGetterOnly(JSContext* ctx, JSValueConst obj, const char* name, JSCFunction* fn,
                      JSCFunctionMagic* magic_fn, int magic, std::string* err) {
    Value getter(ctx, magic < 0 ? JS_NewCFunction(ctx, fn, name, 0)
                                : JS_NewCFunctionMagic(ctx, magic_fn, name, 0, JS_CFUNC_generic_magic, magic));
    if (getter.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 创建 getter ") + name + " 失败";
        return false;
    }
    const JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 属性名 ") + name + " 失败";
        return false;
    }
    // JS_DefinePropertyGetSet 取得 getter / setter 的所有权。
    const int rc = JS_DefinePropertyGetSet(ctx, obj, atom, getter.take(), JS_UNDEFINED,
                                           JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom);
    if (rc < 0) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = std::string("quickjs: 定义 getter ") + name + " 失败";
        return false;
    }
    return true;
}

// 装 ui（三个函数）+ game（只读 getter 绑定）。
bool installHostApi(Impl& impl, std::string* err) {
    JSContext* ctx = impl.ctx;
    Value global = qjs::getGlobalObject(ctx);
    if (global.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 取 globalThis 失败";
        return false;
    }

    bool ok = true;
    Value ui = qjs::newObject(ctx);
    if (ui.isException()) {
        qjs::clearException(ctx);
        ok = false;
        if (err != nullptr) *err = "quickjs: 分配 ui 对象失败";
    }
    if (ok) ok = setFunction(ctx, ui.raw(), "rect", jsUiRect, 1, err);
    if (ok) ok = setFunction(ctx, ui.raw(), "text", jsUiText, 1, err);
    if (ok) ok = setFunction(ctx, ui.raw(), "measure", jsUiMeasure, 2, err);
    if (ok) ok = setProperty(ctx, global.raw(), "ui", std::move(ui), err);

    if (ok) {
        Value game = qjs::newObject(ctx);
        if (game.isException()) {
            qjs::clearException(ctx);
            ok = false;
            if (err != nullptr) *err = "quickjs: 分配 game 对象失败";
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "frame", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Frame), err);
        }
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "fps", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Fps), err);
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "mouse", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Mouse), err);
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "script", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Script), err);
        }
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "worst", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Worst), err);
        // ★ 命中 / 捕获（切片 2 后半）：三个只读 getter，值与其它读数一样**每帧注入**。
        //   `click` 是**一次性**对象（宿主 `takeClick` 每帧只交一次）；`hover` / `active` 是 key。
        //   变异：把它们注册成普通数据属性 / 删掉注册 ⇒ `ui-script-quickjs` 的 key-on-rect 红。
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "click", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Click), err);
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "hover", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Hover), err);
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "active", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::Active), err);
        // ★ D4：F9 的按下沿计数（`game.overlayKeySeq`；无源 ⇒ undefined）。
        if (ok) ok = defineGetterOnly(ctx, game.raw(), "overlayKeySeq", nullptr, jsGameProperty,
                                          static_cast<int>(GameProp::OverlayKeySeq), err);
        // ★ `local_frames` 是**方法**（全对象唯一的非 getter 属性）：按需查询帧列表，宿主不推表。
        //   `JS_DefinePropertyValueStr(..., 0)` ⇒ 不可写 / 不可枚举 / 不可配置（strict 赋值 ⇒ TypeError）。
        //   变异：把它改成普通数据属性 / 删掉注册 ⇒ `ui-frames` 的 JS 面用例红。
        if (ok) {
            Value local_frames(ctx, JS_NewCFunction(ctx, jsGameLocalFrames, "local_frames", 0));
            if (local_frames.isException()) {
                qjs::clearException(ctx);
                ok = false;
                if (err != nullptr) *err = "quickjs: 创建 game.local_frames 失败";
            } else if (JS_DefinePropertyValueStr(ctx, game.raw(), "local_frames", local_frames.take(), 0) < 0) {
                qjs::clearException(ctx);
                ok = false;
                if (err != nullptr) *err = "quickjs: 定义 game.local_frames 失败";
            }
        }
        // ★ `render` / `draws` 不装在**经典** `game` 上：它们只属于 `RenderCtx.game`
        //   （见 `buildRenderCtx`），经典 `game` 的消费者（hud.js）没有"本帧渲染元素"这个概念。
        if (ok) {
            impl.game_obj = std::move(game);  // 持有（getter 每次 dup 返回）
            if (!defineGetterOnly(ctx, global.raw(), "game", jsGameObject, nullptr, -1, err)) {
                impl.game_obj.reset();
                ok = false;
            }
        }
    }

    // ★ `host`（切片 3）：**方法表**（像 `ui`），不是读数（像 `game`）⇒ 普通函数属性。
    //   对象**恒存在**；ops 缺失是调用时的 TypeError（见 `jsHostProfileBegin`）。
    if (ok) {
        Value host = qjs::newObject(ctx);
        if (host.isException()) {
            qjs::clearException(ctx);
            ok = false;
            if (err != nullptr) *err = "quickjs: 分配 host 对象失败";
        }
        if (ok) ok = setFunction(ctx, host.raw(), "profileBegin", jsHostProfileBegin, 1, err);
        if (ok) ok = setFunction(ctx, host.raw(), "profileEnd", jsHostProfileEnd, 0, err);
        // ★ D2：`host.config` 是 **getter**（不是方法/数据属性）：每次访问按"这一帧有没有桥"
        //   现算 —— 有桥 ⇒ 与 `ctx.config` 同形的对象；没有桥 ⇒ **`undefined`**（⛔ 不抛：
        //   HUD 每帧都要读，不能让一个 optional 能力把整个叠层打黑）。
        if (ok) ok = defineGetterOnly(ctx, host.raw(), "config", jsHostConfig, nullptr, -1, err);
        if (ok) ok = setProperty(ctx, global.raw(), "host", std::move(host), err);
    }
    return ok;
}

// =======================================================================================
// ES module（第五节）：路径归一化 / specifier 分类 / normalize / loader / drain / rejection
// ★ 全部字符串都用 '/' 分隔（缓存键与根目录比较同一套；Windows 的 `\` 在入口就折成 '/'）。
// =======================================================================================

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> parts;
    std::string part;
    for (const char c : path) {
        if (c == '/' || c == '\\') {
            if (!part.empty()) {
                parts.push_back(part);
                part.clear();
            }
        } else {
            part.push_back(c);
        }
    }
    if (!part.empty()) parts.push_back(part);
    return parts;
}

// `E:` / `C:` 这种盘符段：`..` 不许把它弹掉（否则绝对路径会"逃出盘符"）。
bool isDrivePart(const std::string& part) {
    return part.size() == 2 && std::isalpha(static_cast<unsigned char>(part[0])) && part[1] == ':';
}

std::string joinPath(const std::vector<std::string>& parts, bool absolute) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) out += '/';
        out += parts[i];
    }
    if (absolute) out = "/" + out;
    return out;
}

// **纯文本**归一化（⛔ 不查盘、不解析大小写）：折叠 `.` / `..`，分隔符统一成 '/'。
// `..` 在"根"上夹住（绝对路径不越界；相对路径保留前导 `..` 以便调用方判逃逸）。
std::string normalizePath(const std::string& path) {
    const bool absolute = !path.empty() && (path[0] == '/' || path[0] == '\\');
    std::vector<std::string> out;
    for (const std::string& part : splitPath(path)) {
        if (part == "." || part.empty()) continue;
        if (part == "..") {
            if (!out.empty() && out.back() != ".." && !isDrivePart(out.back())) {
                out.pop_back();
            } else if (!absolute && (out.empty() || out.back() == "..")) {
                out.push_back("..");
            }
            continue;  // 绝对路径 / 盘符根上：夹住（不越界）
        }
        out.push_back(part);
    }
    return joinPath(out, absolute);
}

std::string pathDirName(const std::string& path) {
    const std::size_t at = path.find_last_of("/\\");
    if (at == std::string::npos) return {};
    return normalizePath(path.substr(0, at + 1));
}

bool isRelativeSpecifier(const std::string& name) {
    return name.compare(0, 2, "./") == 0 || name.compare(0, 3, "../") == 0 ||
           name.compare(0, 2, ".\\") == 0 || name.compare(0, 3, "..\\") == 0;
}

bool isAbsoluteSpecifier(const std::string& name) {
    if (name.empty()) return false;
    if (name[0] == '/' || name[0] == '\\') return true;  // POSIX 根 / UNC
    return name.size() >= 2 && std::isalpha(static_cast<unsigned char>(name[0])) && name[1] == ':';
}

// `data:` / `http:` / `file:` …（不是路径的方案前缀）。
bool hasScheme(const std::string& name) {
    const std::size_t colon = name.find(':');
    if (colon == std::string::npos || colon == 0) return false;
    for (std::size_t i = 0; i < colon; ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!(std::isalnum(c) || c == '+' || c == '-' || c == '.')) return false;
    }
    return true;
}

// 入口 origin 是否是**文件路径**（`builtin:hud` 这种名字不能当相对 import 的基准）。
bool isFilePathLike(const std::string& name) {
    if (name.empty()) return false;
    const std::size_t colon = name.find(':');
    const std::size_t slash = name.find_first_of("/\\");
    if (colon != std::string::npos && (slash == std::string::npos || colon < slash) &&
        !(colon == 1 && std::isalpha(static_cast<unsigned char>(name[0])))) {
        return false;
    }
    return true;
}

char asciiFold(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

// ASCII 大小写不敏感的**后缀**判据（`suffix` 必须是 ASCII 小写）。
bool endsWithAsciiFold(const std::string& text, const std::string& suffix) {
    if (text.size() < suffix.size()) return false;
    const std::size_t at = text.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        if (asciiFold(text[at + i]) != suffix[i]) return false;
    }
    return true;
}

// `.ts` / `.mts` 的宿主判据（**唯一实现**；ASCII 大小写不敏感）。
// ★ 为什么只看扩展名：ng 的公开 API 没有"带 flags 的 module 探测"（`JS_DetectModule` 只收源码），
//   而 `JS_EVAL_FLAG_TYPESCRIPT` 只能由调用方传 ⇒ 宿主只能按**来源**判。
// ★ `.js` **永远**返回 0：这是 `.js` 行为逐字节不变的机械保证（补丁的所有钩子都在 `s->ts` 里）。
// ★ `builtin:hud` 这类非路径 origin 没有扩展名 ⇒ 0（HUD 的 `.ts` 不在本轮范围）。
bool hasTypeScriptExtension(const std::string& name) {
    return endsWithAsciiFold(name, ".ts") || endsWithAsciiFold(name, ".mts");
}

// 四处 `JS_Eval` 共用：`.ts` / `.mts` ⇒ `JS_EVAL_FLAG_TYPESCRIPT`；其余（含 `.js`）⇒ 0。
int tsFlags(const std::string& origin) {
    return hasTypeScriptExtension(origin) ? JS_EVAL_FLAG_TYPESCRIPT : 0;
}

// resolved 是否**在 root 之下**（root 本身不算：它是目录）。空 root = "相对 cwd 的当前目录"。
bool pathWithinRoot(const std::string& path, const std::string& root) {
    if (path.empty()) return false;
    if (root.empty()) return !(path.size() >= 2 && path[0] == '.' && path[1] == '.') && !isAbsoluteSpecifier(path);
    if (root == "/") return path.size() > 1 && path[0] == '/';
    if (path.size() <= root.size()) return false;
#ifdef _WIN32
    for (std::size_t i = 0; i < root.size(); ++i) {
        if (asciiFold(path[i]) != asciiFold(root[i])) return false;
    }
#else
    if (path.compare(0, root.size(), root) != 0) return false;
#endif
    return path[root.size()] == '/';
}

// 在**导入方源码**里找 specifier 字面量的 `<line>:<col>`（1 基）。
// ★ 引擎的 resolve 期错误没有 JS 栈（我们的 normalize 抛的错发生在编译期），但"必须带
//   origin:line:col 形状"是合同 ⇒ 用源码里的字面量位置补上（只用于错误文本，不参与解析）。
std::string locateSpecifier(const std::map<std::string, std::string>& sources, const std::string& base,
                            const std::string& spec) {
    const auto it = sources.find(base);
    if (it == sources.end()) return {};
    const std::string& source = it->second;
    std::size_t at = std::string::npos;
    for (const char quote : {'\'', '"'}) {
        const std::string needle = std::string(1, quote) + spec + quote;
        const std::size_t hit = source.find(needle);
        if (hit != std::string::npos) {
            at = hit + 1;  // 指到 specifier 的第一个字符
            break;
        }
    }
    if (at == std::string::npos) at = source.find(spec);
    if (at == std::string::npos) return {};
    std::size_t line = 1;
    std::size_t line_start = 0;
    for (std::size_t i = 0; i < at; ++i) {
        if (source[i] == '\n') {
            ++line;
            line_start = i + 1;
        }
    }
    return base + ":" + std::to_string(line) + ":" + std::to_string(at - line_start + 1);
}

bool readHostFile(const std::string& path, std::string* out) {
    std::FILE* f = lift::openHostFileUtf8(path, "rb");
    if (f == nullptr) return false;
    char buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out->append(buf, n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    return !bad;
}

// module normalizer：`base_name` = 导入方的模块名（= 归一化后的文件路径），`module_name` = 源码里
// 的 specifier。成功返回 `js_malloc` 的归一化名（引擎用 `js_free` 释放）；失败抛异常返 nullptr。
char* moduleNormalize(JSContext* ctx, const char* base_name, const char* module_name, void* opaque) {
    Impl* impl = static_cast<Impl*>(opaque);
    const std::string base = base_name != nullptr ? base_name : "";
    const std::string name = module_name != nullptr ? module_name : "";
    const auto reject = [&](const std::string& why) -> char* {
        if (impl != nullptr) impl->module_error_at = locateSpecifier(impl->module_sources, base, name);
        JS_ThrowSyntaxError(ctx, "%s", why.c_str());
        return nullptr;
    };
    if (impl == nullptr) return reject("quickjs: module loader 未初始化");
    if (name.empty()) return reject("拒绝空 module specifier");
    if (!isRelativeSpecifier(name)) {
        if (isAbsoluteSpecifier(name)) {
            return reject("拒绝绝对路径 import '" + name + "'（只允许 './x' / '../x' 相对路径）");
        }
        if (hasScheme(name)) {
            return reject("拒绝协议 / data: URL import '" + name + "'（只允许 './x' / '../x' 相对路径）");
        }
        return reject("拒绝 bare specifier '" + name + "'（只允许 './x' / '../x' 相对路径）");
    }
    if (!impl->module_entry_is_path) {
        return reject("入口模块名不是文件路径（" + impl->origin + "）⇒ 不能解析相对 import '" + name + "'");
    }
    const std::string dir = pathDirName(base);
    const std::string resolved = normalizePath(dir.empty() ? name : dir + "/" + name);
    bool within = false;
    for (const std::string& root : impl->module_roots) {
        if (pathWithinRoot(resolved, root)) {
            within = true;
            break;
        }
    }
    if (!within) {
        std::string roots;
        for (const std::string& root : impl->module_roots) {
            if (!roots.empty()) roots += " / ";
            roots += root;
        }
        return reject("拒绝 import '" + name + "'：解析结果越出允许的 import 根目录（" + roots + "）");
    }
    // 同一条 specifier 的首次导入点（只用于 loader 读文件失败时的错误定位）。
    if (impl->module_import_at.find(resolved) == impl->module_import_at.end()) {
        impl->module_import_at[resolved] = locateSpecifier(impl->module_sources, base, name);
    }
    return js_strdup(ctx, resolved.c_str());
}

// module loader：读文件 + 以 `JS_EVAL_TYPE_MODULE|COMPILE_ONLY` 编译 + 解析依赖。
// ★ 失败**不取走**异常：让引擎把同一条异常穿过 `JS_Eval(MODULE)` 还给宿主（err 形状统一）。
JSModuleDef* moduleLoad(JSContext* ctx, const char* module_name, void* opaque) {
    Impl* impl = static_cast<Impl*>(opaque);
    const std::string name = module_name != nullptr ? module_name : "";
    std::string source;
    if (!readHostFile(name, &source)) {
        if (impl != nullptr) {
            const auto it = impl->module_import_at.find(name);
            if (it != impl->module_import_at.end()) impl->module_error_at = it->second;
        }
        JS_ThrowReferenceError(ctx, "读不到模块 '%s'", name.c_str());
        return nullptr;
    }
    if (impl != nullptr) impl->module_sources[name] = source;  // 先记源码：嵌套 import 的定位要用
    // ★ S1b：按**被导入模块名**的扩展名加 TS flag（`lib/*.ts` 被当 JS 解析正是这里）。
    //   `.js` 依赖 ⇒ 0（行为与之前逐字节相同）。
    Value fn(ctx, JS_Eval(ctx, source.c_str(), source.size(), name.c_str(),
                          JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | tsFlags(name)));
    if (fn.isException()) return nullptr;  // 异常留在 ctx 上（带被导入文件的 line:col）
    if (JS_ResolveModule(ctx, fn.raw()) < 0) {
        // ★ 不能 `JS_FreeValue` 一个 module 值：quickjs.c:7176 的 `case JS_TAG_MODULE` 是 `abort()`。
        //   module def 挂在 `ctx->loaded_modules` 上，由 `JS_FreeContext` 统一释放（上游 loader 同形）。
        fn.take();
        return nullptr;
    }
    JSModuleDef* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(fn.raw()));
    fn.take();  // 同上：交给 ctx 的 module 列表
    return module;
}

// drain 到无 pending job。失败（有 job 抛错）⇒ 把那条异常取走并返回 false。
bool drainPendingJobs(Impl& impl, std::string* err) {
    for (int i = 0; i < kMaxPendingJobs; ++i) {
        JSContext* job_ctx = nullptr;
        const int rc = JS_ExecutePendingJob(impl.rt, &job_ctx);
        if (rc == 0) return true;
        if (rc > 0) continue;
        qjs::takeException(job_ctx != nullptr ? job_ctx : impl.ctx, impl.origin, err);
        return false;
    }
    if (err != nullptr) {
        // ★ S2a：文案从"module 求值专用"改成通用 —— drain 现在也服务 Run 回调 / render / tick
        //   （模块求值只是其中一条入口；写死"module 求值"会让 Run 回调超上限时归错因）。
        *err = impl.origin + ": 单入口 microtask 数量超过上限（" + std::to_string(kMaxPendingJobs) + "）";
    }
    return false;
}

// 把"被 Promise reject 的 reason"格式化成与 `qjs::takeException` 相同的 err 形状：
// `<origin>: <message>\n<stack>`（`stack` 来自 module 里 throw 的那一行）。
void formatThrownValue(JSContext* ctx, const std::string& origin, JSValueConst value, std::string* err) {
    std::string text;
    try {
        std::string message;
        std::string stack;
        if (JS_IsObject(value)) {
            Value msg = qjs::getProperty(ctx, value, "message");
            if (msg.isException()) {
                qjs::clearException(ctx);
                msg = Value::undefined(ctx);
            }
            if (!msg.isUndefined() && !msg.isNull() && !qjs::toString(ctx, msg.raw(), &message)) {
                qjs::clearException(ctx);
            }
            Value stack_v = qjs::getProperty(ctx, value, "stack");
            if (stack_v.isException()) {
                qjs::clearException(ctx);
                stack_v = Value::undefined(ctx);
            }
            if (stack_v.isString() && !qjs::toString(ctx, stack_v.raw(), &stack)) {
                qjs::clearException(ctx);
            }
        }
        if (message.empty() && !qjs::toString(ctx, value, &message)) qjs::clearException(ctx);
        if (message.empty()) message = "(no message)";
        text = origin.empty() ? message : (origin + ": " + message);
        if (!stack.empty()) text += "\n" + stack;
    } catch (...) {
        text = origin.empty() ? "quickjs: 取 rejection 时宿主异常" : (origin + ": quickjs: 取 rejection 时宿主异常");
    }
    if (err != nullptr) *err = std::move(text);
}

// 造一个**真正的 `Error` 值**（不抛、不挂 ctx）—— S2b 的 once timeout 要把它当 reject reason。
// ★ 为什么不用 `throwPlainError`：那个是"抛到 ctx 上"（trampoline 的返回形状）；这里要的是
//   一个可以传给 reject 的**值**。`JS_NewError` + `message` 是公开 API，⛔ 不走 Error 构造器
//   （那会多一个调用点，也得进 core-shape ⑧ 的白名单）。
// 失败（极少：分配失败）⇒ 退回字符串 —— reject 的 reason 仍可读，⛔ 不静默吞掉这次超时。
Value makeErrorValue(JSContext* ctx, const std::string& message) {
    Value err(ctx, JS_NewError(ctx));
    if (err.isException()) {
        qjs::clearException(ctx);
        return qjs::newString(ctx, message);
    }
    if (!qjs::setProperty(ctx, err.raw(), "message", qjs::newString(ctx, message))) {
        qjs::clearException(ctx);
        return qjs::newString(ctx, message);
    }
    return err;
}

// 用 `once` 保存的 reject 函数结掉那条 promise（**唯一**的 reject 调用点 ⇒ `JS_Call` 白名单只多这一处）。
// ★ 三个调用方：注册失败 / 组 Tick 失败 / 超时。resolve 是另一条（`runOnceResolve`）；⛔ 不合并
//   （它们各自要传的东西不同，而且 resolve 成功与 reject 失败的语义不能混）。
void rejectOnceValue(JSContext* ctx, JSValueConst reject, const std::string& message) {
    Value err = makeErrorValue(ctx, message);
    JSValueConst args[1] = {err.raw()};
    Value ignored(ctx, JS_Call(ctx, reject, JS_UNDEFINED, 1, args));
    if (ignored.isException()) qjs::clearException(ctx);
}

// resolve 期拒绝（bare specifier / 绝对路径 / data: / `..` 逃逸 / 读不到被导入文件）**没有 JS 栈** ⇒
// 用源码里 specifier 字面量的位置补 `<origin>:<line>:<col>` 形状（只补错文本，不参与解析）。
// ★ 入口（内部 hud 回退的 module 脚本与 `--plugin`）共用这一份：两处各写一段会让形状慢慢分叉。
void appendModuleErrorAt(Impl& impl, std::string* err) {
    if (err == nullptr || impl.module_error_at.empty()) return;
    if (err->find(impl.module_error_at) != std::string::npos) return;
    *err += "\n    at " + impl.module_error_at;
}

// classic 能否**只编译**通过（不执行）：这是"旧语义优先"的探针 —— 能编就绝不走 module。
// ★ S1b：`.ts` / `.mts` 也带 TS flag（对 `.ts` 而言这条探针用不到 —— `load()` 里 `.ts` 直接判
//   module；但"同一个判定"只有一个实现，⛔ 不留一条会按 JS 解析 `.ts` 的旁路）。
bool classicParses(JSContext* ctx, const std::string& source, const std::string& origin) {
    Value fn(ctx, JS_Eval(ctx, source.c_str(), source.size(), origin.c_str(),
                          JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT | JS_EVAL_FLAG_COMPILE_ONLY |
                              tsFlags(origin)));
    if (fn.isException()) {
        qjs::clearException(ctx);  // 探针失败不是错误（可能就是 module 语法），⛔ 不许把异常留到下一次
        return false;
    }
    return true;
}

// =======================================================================================
// UiScript / ScriptRuntime 的实现
// =======================================================================================
class QuickJsScript final : public UiScript {
public:
    explicit QuickJsScript(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
    ~QuickJsScript() override {
        if (impl_) impl_->shutdown();
    }

    bool render(UiBuilder& builder, const UiFrameReadings& readings, std::string* err) override {
        Impl& impl = *impl_;
        if (impl.ctx == nullptr) {
            if (err != nullptr) *err = "quickjs: 脚本已 shutdown";
            return false;
        }
        impl.builder = &builder;
        impl.current = &readings;
        impl.ops = 0;
        impl.overran = false;
        // ★ D2：经典回退 HUD 的 `host.config` 来路 = 本帧 readings 的 `UiHostOps::config`
        //   （非拥有；flushConfig 在 render 返回后还要用它，所以留在 impl 上）。
        impl.render_bridge = readings.host != nullptr ? readings.host->config : nullptr;
        bool ok = false;
        bool js_called = false;
        try {
            js_called = true;
            Value result(impl.ctx, JS_Call(impl.ctx, impl.render.raw(), JS_UNDEFINED, 0, nullptr));
            ok = !result.isException();
            if (!ok) qjs::takeException(impl.ctx, impl.origin, err);
        } catch (...) {
            if (err != nullptr) *err = impl.origin + ": 宿主异常（C++ exception at script boundary）";
            ok = false;
        }
        // ★ S2a：**同一墙钟预算窗内** drain（`deadline_ns` 由 present_sdl 每帧设，此处仍 armed）。
        //   为什么在复位指针之前：continuation 可能继续 `host.*` / `draw.*`（要 builder / current）。
        if (js_called) {
            std::string drain_err;
            if (!drainPendingJobs(impl, &drain_err) && ok) {
                ok = false;
                if (err != nullptr) *err = drain_err.empty() ? (impl.origin + ": microtask drain 失败") : drain_err;
            }
        }
        // ★ 无论成败都复位指针：下一次 render 不能看到上一次的 builder / readings。
        impl.builder = nullptr;
        impl.current = nullptr;
        return ok;
    }

    // ★ D2：经典回退 HUD 的 `host.config` 写盘口（render 之后由 present_sdl 调一次）。
    void flushConfig(std::string* warn) override {
        if (impl_ != nullptr && impl_->render_bridge != nullptr) {
            impl_->render_bridge->flushIfDirty(warn);
        }
    }
    // ★ D2：桥的实现（`PluginHost`）比本脚本**先析构** ⇒ 宿主在它失效前调这里清掉缓存，
    //   否则 shutdown 时会对已销毁的对象调虚函数（实测 = 宿主 0xC0000005）。
    void forgetConfigBridge() override {
        if (impl_ != nullptr) impl_->render_bridge = nullptr;
    }

    void setBudget(std::uint64_t deadline_ns, std::uint32_t op_limit) override {
        impl_->deadline_ns = deadline_ns;
        impl_->op_limit = op_limit;
    }

    bool overran() const override { return impl_->overran; }

    void shutdown() override { impl_->shutdown(); }

private:
    std::unique_ptr<Impl> impl_;
};

// =======================================================================================
// `createImpl`：一个实例的**全部语言无关装配**（runtime / context / 三个预算 / 沙箱 / 宿主 API）
// ★ 两条入口都走这里：内部 hud 回退的 classic/module 脚本（`QuickJsRuntime::load`）与 `--plugin` 的
//   ES module（`makeQuickJsPlugin`）。⛔ 不要各写一份 —— 那会让沙箱的删除项 / 内存上限 /
//   interrupt 回调在两条路上**静默分叉**（一个入口删了 `Function.prototype.constructor`、
//   另一个忘了，没有任何症状）。
// =======================================================================================
std::unique_ptr<Impl> createImpl(const std::string& origin, FontEngine* font, std::string* err) {
    auto impl = std::make_unique<Impl>();
    impl->origin = origin;
    impl->font = font;

    impl->rt = JS_NewRuntime();
    if (impl->rt == nullptr) {
        if (err != nullptr) *err = origin + ": quickjs: JS_NewRuntime 失败";
        return nullptr;
    }
    // ★ 三个预算在**建 context 之前**设（context §5）。
    JS_SetMemoryLimit(impl->rt, kMemoryLimitBytes);
    JS_SetMaxStackSize(impl->rt, kStackLimitBytes);
    JS_SetInterruptHandler(impl->rt, &interruptHandler, impl.get());
#ifndef NDEBUG
    // 开发构建：JS_FreeRuntime 时把泄漏的对象 / 字符串打出来；产品构建（NDEBUG）关。
    JS_SetDumpFlags(impl->rt, JS_DUMP_LEAKS);
#endif

    impl->ctx = JS_NewContextRaw(impl->rt);
    if (impl->ctx == nullptr) {
        if (err != nullptr) *err = origin + ": quickjs: JS_NewContextRaw 失败";
        return nullptr;
    }
    JS_SetContextOpaque(impl->ctx, impl.get());
    JS_AddIntrinsicBaseObjects(impl->ctx);
    // ★ 必须加：只为让**宿主**的 JS_Eval 能编译脚本（文件头 §1）；随后把脚本入口删掉。
    JS_AddIntrinsicEval(impl->ctx);
    // ★ module 求值返回 Promise（顶层 await 也是它）⇒ 必须加；**不删** globalThis.Promise
    //   （用户裁决 2026-11-19：沙箱不是安全边界，保留的删除只有功能目的；文件头 §1.5）。
    if (JS_AddIntrinsicPromise(impl->ctx) < 0) {
        if (err != nullptr) *err = origin + ": quickjs: JS_AddIntrinsicPromise 失败";
        return nullptr;
    }

    std::string setup_err;
    if (!installSandbox(*impl, &setup_err) || !installHostApi(*impl, &setup_err)) {
        // 沙箱 / 注入是**宿主**的失败：有引擎异常就经 takeException 取走（带 origin:line:col），
        // 没有就用我们自己点名的文本。⛔ 两条路径都必须让 ctx 干净地走出 load。
        if (JS_HasException(impl->ctx)) {
            qjs::takeException(impl->ctx, origin, err);
        } else if (err != nullptr) {
            *err = origin + ": " + setup_err;
        }
        return nullptr;
    }
    // ★ S2a：指令点 → JS 的反向通道。注册点放在**唯一装配点**的末尾：前面的任何失败
    //   （runtime / context / 沙箱）都不会留下一个已注册的悬垂 `Impl*`。
    //   `user` = 本实例；`Impl::shutdown` 第一行注销（幂等）。
    impl->owner_thread = std::this_thread::get_id();
    {
        lift::InstrHookSink sink;
        sink.user = impl.get();
        sink.on_hits = &implOnInstrHits;
        sink.on_released = &implOnInstrReleased;
        lift::instrHookAddSink(sink);
    }
    return impl;
}

class QuickJsRuntime final : public ScriptRuntime {
public:
    std::unique_ptr<UiScript> load(const std::string& source, const std::string& origin, FontEngine* font,
                                   std::string* err) override {
        std::unique_ptr<Impl> impl = createImpl(origin, font, err);
        if (impl == nullptr) return nullptr;

        // ---- 检测（文件头 §5）：classic 能编就绝不走 module（hud 回退的 classic 语义优先）；编不过才问
        //      `JS_DetectModule`（它把源码当 module 编一次）。★ 不能只看 DetectModule：0.18.0 对
        //      普通 classic 脚本也返 true（`quickjs.c:64939` 先置 `is_module = true`）。
        // ★ S1b：`.ts` / `.mts` 入口**直接判 module**，跳过 classic / DetectModule ——
        //   ng 的公开探测 API 没有 flags（`JS_DetectModule` 会把 `interface` 开头的 `.ts` 当 JS 编），
        //   而 `--plugin` 本来就强制 module；一般 `load` 的 `.ts` 只能是 module。
        //   `builtin:hud` 这类非路径 origin 没有扩展名 ⇒ 这条不生效（行为与之前相同）。
        const bool ts_entry = hasTypeScriptExtension(origin);
        const bool classic_ok = !ts_entry && classicParses(impl->ctx, source, origin);
        const bool is_module =
            ts_entry || (!classic_ok && JS_DetectModule(source.c_str(), source.size()));
        if (is_module) {
            impl->module_entry_is_path = isFilePathLike(origin);
            impl->module_roots.push_back(pathDirName(origin));
            impl->module_sources[origin] = source;  // 入口源码：错误定位要用
            JS_SetModuleLoaderFunc(impl->rt, moduleNormalize, moduleLoad, impl.get());
        }

        Value eval_result(impl->ctx, JS_Eval(impl->ctx, source.c_str(), source.size(), origin.c_str(),
                                             (is_module ? JS_EVAL_TYPE_MODULE
                                                        : (JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT)) |
                                                 tsFlags(origin)));
        if (eval_result.isException()) {
            qjs::takeException(impl->ctx, origin, err);
            // resolve 期拒绝（bare / 绝对 / data: / 逃逸 / 读不到文件）没有 JS 栈 ⇒ 用源码里
            // specifier 字面量的位置补形状（唯一实现在 `appendModuleErrorAt`）。
            if (is_module) appendModuleErrorAt(*impl, err);
            return nullptr;
        }
        if (is_module) {
            // module 求值返回 Promise ⇒ drain 到无 job，再查 rejection（⛔ 不许静默吞）。
            std::string drain_err;
            if (!drainPendingJobs(*impl, &drain_err)) {
                if (err != nullptr) *err = drain_err.empty() ? (origin + ": module 求值失败") : drain_err;
                return nullptr;
            }
            const JSPromiseStateEnum state = JS_PromiseState(impl->ctx, eval_result.raw());
            if (state == JS_PROMISE_REJECTED) {
                Value reason(impl->ctx, JS_PromiseResult(impl->ctx, eval_result.raw()));
                formatThrownValue(impl->ctx, origin, reason.raw(), err);
                return nullptr;
            }
            if (state == JS_PROMISE_PENDING) {
                if (err != nullptr) {
                    *err = origin + ": module 顶层 await 没有可执行的异步来源（module 求值未完成）";
                }
                return nullptr;
            }
        }

        Value global = qjs::getGlobalObject(impl->ctx);
        if (global.isException()) {
            qjs::takeException(impl->ctx, origin, err);
            return nullptr;
        }
        Value render = qjs::getProperty(impl->ctx, global.raw(), "render");
        if (render.isException()) {
            qjs::takeException(impl->ctx, origin, err);
            return nullptr;
        }
        if (!render.isFunction()) {
            if (err != nullptr) {
                *err = origin +
                       ": 脚本没有定义 `globalThis.render`（入口约定 = globalThis.render = function "
                       "render() { … }；它必须是函数）";
            }
            return nullptr;
        }
        impl->render = std::move(render);
        return std::make_unique<QuickJsScript>(std::move(impl));
    }
};

// =======================================================================================
// 插件（C2a/C2b）：`export default PluginModule` + `ctx`（RunCtx / RenderCtx）的绑定
//
// 合同：`docs/03-emulator/plugin-runtime.md` §4.4c（render 只画）/ §4.5 / §4.6 / §5 C2 /
//       §6 行 9·11·12·26·30·34。
// 父级裁决：`.tmp/plugin-runtime/c2-decisions.md` D-C2-3（不支持的 style ⇒ TypeError）、
//       D-C2-5（headless + render 只警告一次）、D-C2-6（`ctx.read.frameHash` **不安装**）、
//       D-C2-7（`Tick.now` 是命中那一拍的快照；`ctx.run`/`ctx.dispatch`
//       不安装）、D-C2-9（`finish`/`quit` 的出口）。
//
// ★ **两条入口按 flag 选择**（⛔ 不按"有没有 default 猜"，测绘 §6-③）：
//   内部 hud 回退仍走 `QuickJsRuntime::load`（classic 优先，读 `globalThis.render`）；
//   `--plugin` 走 `makeQuickJsPlugin`（**强制 module**，只读 default 导出）。
//   ⇒ 一个同时带 `export default` 与 `globalThis.render` 的文件，行为不随实现漂。
//
// ★ **`ctx` 是每次回调新建的值对象**（`Tick.now` 是命中那一拍的快照，D-C2-7）：
//   RunCtx 的成员 = `at/once/waitAny/task/off/delay/finish/quit/exit/fail/config/appdata/patch/read/params/profile`；
//   ⛔ **没有** `draw`（C2b 只装在 RenderCtx 上）、`run`/`dispatch`（C5）、
//   `sample`/`screenshot`（永远不做）、`edit`/`input`（guest 写只走 `Tick`）。
//   `api-surface` 用例断言这些**缺席**（不是"有但抛"）。
//   RenderCtx（C2b，**每帧新建**）= `ui/draw/game/config`（**四成员**；见下面的
//   `buildRenderCtx`）。`read/params/log/profile` 是 RunCtx 的面，⛔ 不装在渲染面。
//
// ★ **`ctx.ui` 是宿主本地的 JS 状态**：数据面 = `Impl::ui_data`（一个 JS 对象），可见性 =
//   `Impl::ui_visible`。⛔ 不进 guest / 不进 Edit / 不进存档。RunCtx 与 RenderCtx **共用**
//   这两个字段 ⇒ "onTrigger 写入、下一次 render 可见"是同一份数据的事实，不是同步机制。
//
// ★ **trigger 对象表**：JS 对象只带 id（`TriggerRef`），真值在 `Impl::triggers`；finalizer 扣引用。
//   同一个 `TriggerState` 在不同 JS 对象之间共享 ⇒ "同一对象重新 arm 续计 maxFires" 照样成立。
// =======================================================================================

// ---- 插件侧的 InputPoint 名字 ----
// ★ d.ts 是 **camelCase**（`keyLevel` / `peekMsg` / `msgWait` / `queueStatus`），而宿主侧的
//   `inputPointName()` 是 PascalCase（`KeyLevel` / `PeekMessage` …）。⛔ 不要复用那个函数：
//   它是 `--input-plan` trace 的读数面，两套名字各有消费者。
struct PluginPointName {
    const char* js;
    lift::InputPoint point;
};

constexpr PluginPointName kPluginPointNames[] = {
    {"keyLevel", lift::InputPoint::KeyLevel},       {"cursorPos", lift::InputPoint::CursorPos},
    {"peekMsg", lift::InputPoint::PeekMsg},         {"getMsg", lift::InputPoint::GetMsg},
    {"msgWait", lift::InputPoint::MsgWait},         {"waitMessage", lift::InputPoint::WaitMessage},
    {"queueStatus", lift::InputPoint::QueueStatus}, {"translate", lift::InputPoint::Translate},
    {"dispatch", lift::InputPoint::Dispatch},       {"setCursorPos", lift::InputPoint::SetCursorPos},
    // ★ F5-R2（父级裁决）：`fileRead` **也是**名字表的一员 —— `InputPoint::FileRead` 是 11 个投递点
    //   之一（`kernel32!ReadFile` 的"文件读完"事件源），d.ts 的并集已经在 F5-R1 里补上它
    //   ⇒ 运行期词表必须能**解析**它（否则 `atReadPoint("fileRead", …)` 与 `Tick.now.point` 的
    //   同一个名字一边能给、一边抛 TypeError）。⛔ 不要只让 `pluginPointName()`（输出侧）认它。
    {"fileRead", lift::InputPoint::FileRead},
};

const char* pluginPointName(lift::InputPoint point) {
    if (point == lift::InputPoint::Count) return "any";
    for (const PluginPointName& named : kPluginPointNames) {
        if (named.point == point) return named.js;
    }
    // 到不了（`kPluginPointNames` 现在覆盖了除 `Count` 以外的全部 11 个投递点）；兜底仍如实返回
    // 一个名字而不是冒充 `"any"`（那会让 trace 说谎）。
    return "fileRead";
}

bool parsePluginPoint(JSContext* ctx, JSValueConst value, lift::InputPoint* out, std::string* why) {
    std::string text;
    if (!JS_IsString(value) || !qjs::toString(ctx, value, &text)) {
        qjs::clearException(ctx);
        *why = "point 必须是字符串";
        return false;
    }
    if (text == "any") {
        *out = lift::InputPoint::Count;
        return true;
    }
    for (const PluginPointName& named : kPluginPointNames) {
        if (text == named.js) {
            *out = named.point;
            return true;
        }
    }
    *why = "point 不认识：'" + text + "'（any | keyLevel | cursorPos | peekMsg | getMsg | msgWait | " +
           "waitMessage | queueStatus | translate | dispatch | setCursorPos | fileRead）";
    return false;
}

// `tick.edit` / `ctx.read.global.get` 的 `kind` 参数（d.ts 的 `GlobalKind` = "int" | "uint" | "float" | "string"）。
bool parseGlobalKindArg(JSContext* ctx, JSValueConst value, lift::GlobalKind* out, std::string* why) {
    std::string text;
    if (!JS_IsString(value) || !qjs::toString(ctx, value, &text)) {
        qjs::clearException(ctx);
        *why = "kind 必须是 'int' | 'uint' | 'float' | 'string'";
        return false;
    }
    if (text == "int") {
        *out = lift::GlobalKind::Int;
        return true;
    }
    if (text == "uint") {
        *out = lift::GlobalKind::Uint;
        return true;
    }
    if (text == "float") {
        *out = lift::GlobalKind::Float;
        return true;
    }
    if (text == "string") {
        *out = lift::GlobalKind::String;
        return true;
    }
    *why = "kind 必须是 'int' | 'uint' | 'float' | 'string'（收到 '" + text + "'）";
    return false;
}

// 宿主回调面（回调外恒 nullptr ⇒ 一律 TypeError，⛔ 不静默 no-op）。
lift::ui::PluginCallHost* callHost(JSContext* ctx) {
    Impl* impl = implOf(ctx);
    return impl != nullptr ? impl->call_host : nullptr;
}

// ★ P0：**Run 侧入口**的统一门（H1/H2 取消后的唯一判据）。
//   允许 = 有宿主来路 **且** 在一个 Run 侧入口里（`call()` / `runInstrHits()` / `pumpImpl()`）
//   **且** Run 还没到终态。reject 的两个面：
//     · `renderFrame()` ⇒ `in_run_entry == false`（存下来的 RunCtx 在 render 里仍 TypeError）；
//     · `finish` / `fail` / `quit` 之后 ⇒ `runTerminal()`（同一 Run 里不再收新工作 / 不再改终态）。
//   ⛔ 不要退回 `host->inCallback()`：那只覆盖 `start` / `onTrigger`，会把 task continuation / 泵 /
//      tick handler 全挡掉（H1/H2 正是父级裁决要取消的那两条）。
bool runSideAllowed(Impl* impl, lift::ui::PluginCallHost* host) {
    return impl != nullptr && host != nullptr && impl->in_run_entry && !host->runTerminal();
}

// ---- `ctx.*` 的 trampoline 前置声明 ----
// ★ 为什么需要：`buildRunCtx` / `makeUiObject` 比它们的定义**先用**。这个匿名命名空间里没有
//   "头文件里统一声明"这回事 ⇒ 显式列一次（⛔ 不要靠挪定义顺序凑）。
//   函数体在下面（`ctx` 的成员构造之后），顺序与 d.ts 的成员顺序一致。
// ★ S2c-2：Tick 的写面（门 = `editAttached()` / `inputAttached()` + tick 未 stale）。
JSValue jsTickEditGlobalSet(JSContext*, JSValueConst, int, JSValueConst*);
// ★ 持久 local 写（`tick.edit.local.set`）：只当前帧、**不登记恢复**（与 `tick.patch` 相反）。
JSValue jsTickEditLocalSet(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickInputClick(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickInputMove(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickInputDown(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickInputUp(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickInputStatus(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickPatch(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxReadGlobalGet(JSContext*, JSValueConst, int, JSValueConst*);
// ---- B 片：`ctx.patch.*`（ADV 日文反查索引；只 RunCtx）----
JSValue jsCtxPatchLookup(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxPatchGroup(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxPatchLayout(JSContext*, JSValueConst, int, JSValueConst*);
// ---- S2b：异步面（`once` 返回 Promise；`task` 登记一个协程）----
JSValue jsCtxOnce(JSContext*, JSValueConst, int, JSValueConst*);
// ---- P0：`ctx.delay(ms)` → `Promise<void>`（墙钟；NON-DIFFABLE；由泵推进）----
JSValue jsCtxDelay(JSContext*, JSValueConst, int, JSValueConst*);
// ---- P1-fix S2：`ctx.waitAny(arms, { timeoutMs })` → `Promise<{index, tick}>` ----
JSValue jsCtxWaitAny(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxTask(JSContext*, JSValueConst, int, JSValueConst*);
// ---- S2c：同步订阅面（`at` / `off`）与 Tick 的只读 `local` ----
JSValue jsCtxAt(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxOff(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickLocalInt(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickLocalPtr(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsTickLocalPtrDword(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxUiShow(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxUiHide(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxUiSet(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxUiVisible(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxUiGet(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxLog(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxProfileBegin(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxProfileEnd(JSContext*, JSValueConst, int, JSValueConst*);
// ★ per-plugin profile（`--plugin-profile`）：RunCtx.profile 的两个新成员（门 = `runSideAllowed` +
//   `Impl::profile_on`；关着时 **TypeError**，⛔ 不返回 [] / 一片 0）。
JSValue jsCtxProfilePlugins(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxProfileReset(JSContext*, JSValueConst, int, JSValueConst*);
// ★ P0：`ctx.once` 的 where 与 `ctx.at` **同一份**校验（`readAtWhere`；定义在下面）。
bool readAtWhere(JSContext*, JSValueConst, lift::InstrHookWhere*, std::string*);
// ★ P0：`ctx.delay` 的 `ms` 也用同一套严格整数口径（`readAtWhereU32`；定义在下面）。
bool readAtWhereU32(JSContext*, const Value&, const char*, double, double, std::uint32_t*,
                    std::string*);
JSValue jsCtxFail(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxFinish(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxQuit(JSContext*, JSValueConst, int, JSValueConst*);
// ★ 第四个出口：显式退出 + verdict（停因 `plugin-exit`；host exit 0 / 2）。
JSValue jsCtxExit(JSContext*, JSValueConst, int, JSValueConst*);
// ---- AppData（同步只读宿主 I/O；只 RunCtx；宿主段包 `HostPause`）----
JSValue jsCtxAppDataStat(JSContext*, JSValueConst, int, JSValueConst*);
// ---- Config（域式 JSON 配置；RunCtx 的 `ctx.config` 与经典回退 HUD 的 `host.config`）----
// ★ 一份实现体、两条门（`configCall` 判定）：Run 侧入口（`runSideAllowed` = Run 回调 / task
//   continuation / 泵）与 render 帧（`impl.current`/`builder` + 不可枚举的 `__render` 标记）。
//   ⛔ 不要复制第二套校验 / 值转换。
Value makeConfigObject(Impl&, bool render);
JSValue jsCtxConfigDomain(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxConfigGet(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxConfigHas(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxConfigSet(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxConfigDelete(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxConfigAll(JSContext*, JSValueConst, int, JSValueConst*);
// ---- C2b：`RenderCtx` 的 trampoline（`draw` / `read` / `game`；`ui` / `params` / `log` 复用 RunCtx 那几个）
JSValue jsCtxDrawRect(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxDrawText(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxDrawMeasure(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxReadFrames(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsCtxReadScriptPos(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsRenderGameMouse(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsRenderGameLocalFrames(JSContext*, JSValueConst, int, JSValueConst*);
// ★ S2：`RenderCtx.profile` 的 trampoline 与 RunCtx 的**分开两份**（`jsCtxProfile*` 走
//   `runSideAllowed` ⇒ render 里 `in_run_entry == false` ⇒ 存下来的 RunCtx 调 profile 仍 TypeError；
//   `RenderCtx.profile` 自己的那份判 `impl.current != nullptr`）。见
//   `plugin/render-stored-runctx-rejected`。
JSValue jsRenderProfileBegin(JSContext*, JSValueConst, int, JSValueConst*);
JSValue jsRenderProfileEnd(JSContext*, JSValueConst, int, JSValueConst*);

// 小工具：读一个**必填**整数（`undefined` ⇒ 失败；非有限 ⇒ 失败，⛔ 不静默变 0）。
bool readPluginInt(JSContext* ctx, JSValueConst obj, const char* name, bool required, std::int64_t dflt,
                   std::int64_t* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        if (required) {
            *why = std::string(name) + " 缺失（必须是数字）";
            return false;
        }
        *out = dflt;
        return true;
    }
    if (!v.isNumber()) {
        *why = std::string(name) + " 必须是数字";
        return false;
    }
    double d = 0.0;
    if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 必须是有限数字";
        return false;
    }
    *out = static_cast<std::int64_t>(d);
    return true;
}

// 小工具：读一个可选字符串（缺省 ⇒ 空串；`null` 当缺省）。
bool readPluginText(JSContext* ctx, JSValueConst obj, const char* name, std::string* out, std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined() || v.isNull()) {
        out->clear();
        return true;
    }
    if (!qjs::toString(ctx, v.raw(), out)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成 UTF-8 字符串";
        return false;
    }
    return true;
}

// `opts.name`（必填、非空）+ `opts.mode`（"once" | "reenter"）+ `opts.timeoutMs` / `opts.maxFires`。
bool defineReadOnly(JSContext* ctx, JSValueConst obj, const char* name, Value value) {
    if (JS_DefinePropertyValueStr(ctx, obj, name, value.take(), JS_PROP_ENUMERABLE) < 0) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

// `tick.input.*` / `tick.edit` 的回执对象（d.ts `Receipt` 的五个字段；`code` 只在失败时给）。
Value makeReceiptObject(JSContext* ctx, bool accepted, bool queued, bool applied, const char* code,
                        std::uint64_t seq, std::uint64_t id) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    bool ok = qjs::setProperty(ctx, obj.raw(), "accepted", qjs::newBool(ctx, accepted)) &&
              qjs::setProperty(ctx, obj.raw(), "queued", qjs::newBool(ctx, queued)) &&
              qjs::setProperty(ctx, obj.raw(), "applied", qjs::newBool(ctx, applied)) &&
              qjs::setProperty(ctx, obj.raw(), "seq", qjs::newInt64(ctx, static_cast<std::int64_t>(seq))) &&
              qjs::setProperty(ctx, obj.raw(), "id", qjs::newInt64(ctx, static_cast<std::int64_t>(id)));
    if (ok && code != nullptr) ok = qjs::setProperty(ctx, obj.raw(), "code", qjs::newString(ctx, code));
    if (!ok) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return obj;
}

// `ctx.ui.state` 的数据对象（`ctx.ui` 的写入面都在它上面；RenderCtx.ui 读同一份）。
Value makeUiObject(Impl& impl) {
    JSContext* ctx = impl.ctx;
    Value ui = qjs::newObject(ctx);
    if (ui.isException()) return ui;
    bool ok = setFunction(ctx, ui.raw(), "show", jsCtxUiShow, 2, nullptr) &&
              setFunction(ctx, ui.raw(), "hide", jsCtxUiHide, 1, nullptr) &&
              setFunction(ctx, ui.raw(), "set", jsCtxUiSet, 2, nullptr) &&
              setFunction(ctx, ui.raw(), "visible", jsCtxUiVisible, 1, nullptr) &&
              setFunction(ctx, ui.raw(), "get", jsCtxUiGet, 1, nullptr);
    if (ok) {
        // `ctx.ui.state` = 数据面本身（同一个对象 ⇒ 插件侧直接读写看到的是一份）。
        ok = defineReadOnly(ctx, ui.raw(), "state", impl.ui_data.dup());
    }
    if (!ok) return Value::exception(ctx);
    return ui;
}

// ★ S2c-2：`edit` / `input` 两个 API 对象**只挂在 Tick 上**（guest 写的唯一入口）：
//   门 = `*Attached()` + `tickRefOf` 未 stale。⛔ 不复制第二套校验 / 回执。
// ★ `edit` 现在有两个成员：`global.set`（跨帧 script global，经 `EditSink`）与
//   `local.set`（本帧 int local，经 `instr_hook`；**持久、不还原**、只当前帧）。
Value makeEditApi(Impl& impl) {
    JSContext* ctx = impl.ctx;
    Value edit = qjs::newObject(ctx);
    Value global = qjs::newObject(ctx);
    Value local = qjs::newObject(ctx);
    if (edit.isException() || global.isException() || local.isException()) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    if (!setFunction(ctx, global.raw(), "set", jsTickEditGlobalSet, 3, nullptr) ||
        !setFunction(ctx, local.raw(), "set", jsTickEditLocalSet, 2, nullptr) ||
        !qjs::setProperty(ctx, edit.raw(), "global", std::move(global)) ||
        !qjs::setProperty(ctx, edit.raw(), "local", std::move(local))) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return edit;
}

Value makeInputApi(Impl& impl) {
    JSContext* ctx = impl.ctx;
    Value input = qjs::newObject(ctx);
    if (input.isException()) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    const bool ok =
        setFunction(ctx, input.raw(), "click", jsTickInputClick, 3, nullptr) &&
        setFunction(ctx, input.raw(), "move", jsTickInputMove, 2, nullptr) &&
        setFunction(ctx, input.raw(), "down", jsTickInputDown, 1, nullptr) &&
        setFunction(ctx, input.raw(), "up", jsTickInputUp, 1, nullptr) &&
        setFunction(ctx, input.raw(), "status", jsTickInputStatus, 1, nullptr);
    if (!ok) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return input;
}

// ★ 脚本 BIN 注册的两个宿主口（只 RunCtx；2026-12-08）：
//   · `ctx.encodeCp932(text)` → `number[]`（每个元素 0..255）。**码表在宿主**（`core/cp932.*`；
//     CP932 是固定标准，⛔ 不在 TS 里维护第二张表）。
//   · `ctx.mountScriptBins(bins, opts?)` → `number[]`（`0x06000000+i`）。只允许在 `start()` 里调
//     （`host->inCallback()` = Run 回调；start 是唯一在引擎 boot 之前跑的入口）。
//     `bins[i] = { name: string, bytes: number[] }`；`opts.backend = "auto"|"virtual"|"shadow"`。
//   失败 ⇒ **抛 TypeError**（消息带 code），⛔ 不返回空数组冒充成功。
JSValue jsCtxEncodeCp932(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.encodeCp932(text): text 必须是字符串");
        }
        std::string text;
        if (!qjs::toString(ctx, argv[0], &text)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.encodeCp932: text 读取失败");
        }
        std::size_t bad = 0;
        const std::string bytes = lift::utf8ToCp932(text, &bad);
        Value arr = newArray(ctx);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.encodeCp932: 分配数组失败");
        }
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            const std::uint8_t b = static_cast<std::uint8_t>(bytes[i]);
            if (JS_SetPropertyUint32(ctx, arr.raw(), static_cast<std::uint32_t>(i),
                                     JS_NewInt32(ctx, static_cast<int>(b))) < 0) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.encodeCp932: 写数组元素失败");
            }
        }
        if (bad != 0) {
            // 不可编码的码位已按 Windows 的 '?' 落成 0x3F；插件仍能拿到字节（不是失败）。
            // ⚠ 这里没有 host 的 log 面（encode 可在 start 里调），由调用方自己决定是否告警。
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.encodeCp932: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxMountScriptBins(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr || !host->inCallback()) {
            return JS_ThrowTypeError(
                ctx, "ctx.mountScriptBins: 只允许在 start(ctx) 里调用（Run 回调之外不行）");
        }
        if (argc < 1 || !JS_IsArray(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptBins(bins): bins 必须是数组");
        }
        std::uint32_t count = 0;
        {
            Value len_v = qjs::getProperty(ctx, argv[0], "length");
            if (len_v.isException() || !qjs::toUint32(ctx, len_v.raw(), &count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins.length 读取失败");
            }
        }
        if (count == 0) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins 不能为空");
        }
        if (count > 64) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: 最多 64 个 BIN（收到 %u）", count);
        }
        std::string backend = "auto";
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
            if (!JS_IsObject(argv[1]) || JS_IsArray(argv[1])) {
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: opts 必须是对象");
            }
            Value backend_v = qjs::getProperty(ctx, argv[1], "backend");
            if (!backend_v.isException() && !backend_v.isUndefined()) {
                if (!backend_v.isString() || !qjs::toString(ctx, backend_v.raw(), &backend)) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(
                        ctx, "ctx.mountScriptBins: opts.backend 必须是 \"auto\" / \"virtual\" / \"shadow\"");
                }
            } else if (backend_v.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: opts.backend 读取失败");
            }
        }
        std::vector<lift::ui::PluginScriptBin> bins;
        bins.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            Value item(ctx, JS_GetPropertyUint32(ctx, argv[0], i));
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u] 读取失败", i);
            }
            if (!item.isObject() || JS_IsArray(item.raw())) {
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u] 必须是对象", i);
            }
            Value name_v = qjs::getProperty(ctx, item.raw(), "name");
            std::string name;
            if (name_v.isException() || !name_v.isString() || !qjs::toString(ctx, name_v.raw(), &name)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u].name 必须是非空字符串", i);
            }
            if (name.empty()) {
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u].name 为空", i);
            }
            Value bytes_v = qjs::getProperty(ctx, item.raw(), "bytes");
            if (bytes_v.isException() || !JS_IsArray(bytes_v.raw())) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u].bytes 必须是 number[]", i);
            }
            std::uint32_t byte_count = 0;
            {
                Value blen = qjs::getProperty(ctx, bytes_v.raw(), "length");
                if (blen.isException() || !qjs::toUint32(ctx, blen.raw(), &byte_count)) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: bins[%u].bytes.length 读取失败", i);
                }
            }
            lift::ui::PluginScriptBin bin;
            bin.name = std::move(name);
            bin.bytes.reserve(byte_count);
            for (std::uint32_t b = 0; b < byte_count; ++b) {
                Value byte_v(ctx, JS_GetPropertyUint32(ctx, bytes_v.raw(), b));
                std::uint32_t v = 0;
                if (byte_v.isException() || !qjs::toUint32(ctx, byte_v.raw(), &v) || v > 255u) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(ctx,
                                             "ctx.mountScriptBins: bins[%u].bytes[%u] 必须是 0..255 的整数", i, b);
                }
                bin.bytes.push_back(static_cast<std::uint8_t>(v));
            }
            bins.push_back(std::move(bin));
        }
        std::vector<std::uint32_t> ids;
        std::string why;
        bool ok = false;
        {
            HostPause pause(implOf(ctx));
            ok = host->mountScriptBins(bins, backend, &ids, &why);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptBins 失败（%s）", why.c_str());
        }
        Value arr = newArray(ctx);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: 分配 id 数组失败");
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (JS_SetPropertyUint32(ctx, arr.raw(), static_cast<std::uint32_t>(i),
                                     JS_NewInt64(ctx, static_cast<std::int64_t>(ids[i]))) < 0) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptBins: 写 id 数组失败");
            }
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx,
                                 "ctx.mountScriptBins: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.mountScriptFiles(files, opts?)` → `number[]`（`0x06000000+i`）：**产品路径**的脚本 BIN 挂载。
// ★ 插件只交 `{ name, path }`：字节由**宿主**按 path 读（≤ 64 KiB、检查 v4 头），再走
//   `mountScriptBins` 的同一条合成 / 挂载链。⛔ 不从 JS 传 BIN 字节（那会变成运行期构造）。
// ★ 门与 `mountScriptBins` 同一个：只允许在 `start()` 里调（引擎 boot 枚举 `*.AAI` 之前）。
JSValue jsCtxMountScriptFiles(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr || !host->inCallback()) {
            return JS_ThrowTypeError(
                ctx, "ctx.mountScriptFiles: 只允许在 start(ctx) 里调用（Run 回调之外不行）");
        }
        if (argc < 1 || !JS_IsArray(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles(files): files 必须是数组");
        }
        std::uint32_t count = 0;
        {
            Value len_v = qjs::getProperty(ctx, argv[0], "length");
            if (len_v.isException() || !qjs::toUint32(ctx, len_v.raw(), &count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: files.length 读取失败");
            }
        }
        if (count == 0) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: files 不能为空");
        }
        if (count > 64) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: 最多 64 个文件（收到 %u）", count);
        }
        std::string backend = "auto";
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
            if (!JS_IsObject(argv[1]) || JS_IsArray(argv[1])) {
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: opts 必须是对象");
            }
            Value backend_v = qjs::getProperty(ctx, argv[1], "backend");
            if (!backend_v.isException() && !backend_v.isUndefined()) {
                if (!backend_v.isString() || !qjs::toString(ctx, backend_v.raw(), &backend)) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(
                        ctx, "ctx.mountScriptFiles: opts.backend 必须是 \"auto\" / \"virtual\" / \"shadow\"");
                }
            } else if (backend_v.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: opts.backend 读取失败");
            }
        }
        std::vector<lift::ui::PluginScriptFile> files;
        files.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            Value item(ctx, JS_GetPropertyUint32(ctx, argv[0], i));
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: files[%u] 读取失败", i);
            }
            if (!item.isObject() || JS_IsArray(item.raw())) {
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: files[%u] 必须是对象", i);
            }
            lift::ui::PluginScriptFile file;
            Value name_v = qjs::getProperty(ctx, item.raw(), "name");
            if (name_v.isException() || !name_v.isString() || !qjs::toString(ctx, name_v.raw(), &file.name) ||
                file.name.empty()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx,
                                         "ctx.mountScriptFiles: files[%u].name 必须是非空字符串", i);
            }
            Value path_v = qjs::getProperty(ctx, item.raw(), "path");
            if (path_v.isException() || !path_v.isString() || !qjs::toString(ctx, path_v.raw(), &file.path) ||
                file.path.empty()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx,
                                         "ctx.mountScriptFiles: files[%u].path 必须是非空字符串", i);
            }
            files.push_back(std::move(file));
        }
        std::vector<std::uint32_t> ids;
        std::string why;
        bool ok = false;
        {
            HostPause pause(implOf(ctx));
            ok = host->mountScriptFiles(files, backend, &ids, &why);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles 失败（%s）", why.c_str());
        }
        Value arr = newArray(ctx);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: 分配 id 数组失败");
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (JS_SetPropertyUint32(ctx, arr.raw(), static_cast<std::uint32_t>(i),
                                     JS_NewInt64(ctx, static_cast<std::int64_t>(ids[i]))) < 0) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.mountScriptFiles: 写 id 数组失败");
            }
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx,
                                 "ctx.mountScriptFiles: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.updateScriptBin(id, bytes)`：把某个已挂脚本 BIN 换成**等长**的新内容（运行期重建 → 同一 id 生效）。
// ★ 为什么有这个口：引擎只在 boot 时枚举一次 `*.AAI`，但 `call-script` **每次都重开 ALF 读字节**
//   （`0x41C6A0 → 0x40ED40 → 0x4559C0`）⇒ 等长替换对引擎完全透明（它记的 offset/len 不变）。
// ★ 门 = **Run 侧入口**（`runSideAllowed`）：HUD 要在 `ctx.at` 的 handler 里按"回合 / 换图 / 新点"
//   重建 BIN；render 里不行（render 没有 guest 写面，也不做宿主 I/O）。
JSValue jsCtxUpdateScriptBin(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.updateScriptBin: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2 || !JS_IsNumber(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.updateScriptBin(id, bytes): id 必须是数字");
        }
        std::uint32_t id = 0;
        if (!qjs::toUint32(ctx, argv[0], &id)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.updateScriptBin: id 读取失败");
        }
        if (!JS_IsArray(argv[1])) {
            return JS_ThrowTypeError(ctx, "ctx.updateScriptBin(id, bytes): bytes 必须是 number[]");
        }
        std::uint32_t byte_count = 0;
        {
            Value blen = qjs::getProperty(ctx, argv[1], "length");
            if (blen.isException() || !qjs::toUint32(ctx, blen.raw(), &byte_count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.updateScriptBin: bytes.length 读取失败");
            }
        }
        if (byte_count == 0) {
            return JS_ThrowTypeError(ctx, "ctx.updateScriptBin: bytes 不能为空");
        }
        std::vector<std::uint8_t> bytes;
        bytes.reserve(byte_count);
        for (std::uint32_t b = 0; b < byte_count; ++b) {
            Value byte_v(ctx, JS_GetPropertyUint32(ctx, argv[1], b));
            std::uint32_t v = 0;
            if (byte_v.isException() || !qjs::toUint32(ctx, byte_v.raw(), &v) || v > 255u) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.updateScriptBin: bytes[%u] 必须是 0..255 的整数", b);
            }
            bytes.push_back(static_cast<std::uint8_t>(v));
        }
        std::string why;
        bool ok = false;
        {
            HostPause pause(implOf(ctx));
            ok = host->updateScriptBin(id, bytes, &why);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.updateScriptBin 失败（%s）", why.c_str());
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx,
                                 "ctx.updateScriptBin: 宿主异常（C++ exception at script boundary）");
    }
}

// 组一个 `ctx`（RunCtx）。`is_start` 只影响是否带 `now`（两者都有 —— `start` 也有读数）。
bool buildRunCtx(Impl& impl, Value* out) {
    JSContext* ctx = impl.ctx;
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) {
        qjs::clearException(ctx);
        return false;
    }
    bool ok = true;

    // ---- read = { global: { get } }（⛔ frameHash / frames / scriptPos 在 C2a 不存在）----
    if (ok) {
        Value read = qjs::newObject(ctx);
        Value read_global = qjs::newObject(ctx);
        ok = !read.isException() && !read_global.isException();
        if (ok) ok = setFunction(ctx, read_global.raw(), "get", jsCtxReadGlobalGet, 2, nullptr);
        if (ok) ok = qjs::setProperty(ctx, read.raw(), "global", std::move(read_global));
        if (ok) ok = qjs::setProperty(ctx, obj.raw(), "read", std::move(read));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- S2b：异步面 = { once, delay, waitAny, task }（只 RunCtx；RenderCtx 没有）----
    //   `once` 返回 Promise<InstrTick>（timeout 必填 > 0）；`delay` 返回 Promise<void>（墙钟）；
    //   `task` 登记一个 async 协程。三者都让 Run 保持存活（`PluginScript::hasPendingWork`）。
    if (ok) ok = setFunction(ctx, obj.raw(), "once", jsCtxOnce, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "delay", jsCtxDelay, 1, nullptr);
    // ★ P1-fix S2：多臂等待（第一条命中胜出；wall-clock 超时 = 失败截止）——见 `WaitAnyEntry`。
    if (ok) ok = setFunction(ctx, obj.raw(), "waitAny", jsCtxWaitAny, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "task", jsCtxTask, 1, nullptr);
    // ---- S2c：同步订阅面 = { at, off }（只 RunCtx）----
    //   `at` / `once` / `task` / `delay` 的门 = **Run 侧入口**（Run 回调 / task continuation / 泵）；
    //   `off` 门 = `call_host != nullptr`（只减操作 ⇒ tick / 泵 / render 里都能撤）。
    if (ok) ok = setFunction(ctx, obj.raw(), "at", jsCtxAt, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "off", jsCtxOff, 1, nullptr);
    // ---- 脚本 BIN 注册（`ctx.mountScriptBins` / `ctx.updateScriptBin` / `ctx.encodeCp932`）----
    if (ok) ok = setFunction(ctx, obj.raw(), "mountScriptBins", jsCtxMountScriptBins, 2, nullptr);
    // ★ 产品路径：宿主按 path 读**分发文件**（`<distRoot>/plugin-bins/` → 插件模块目录 `bins/`）。
    if (ok) ok = setFunction(ctx, obj.raw(), "mountScriptFiles", jsCtxMountScriptFiles, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "updateScriptBin", jsCtxUpdateScriptBin, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "encodeCp932", jsCtxEncodeCp932, 1, nullptr);
    if (!ok) qjs::clearException(ctx);
    // ---- appdata = { available, path, stat }（同步只读宿主 I/O；**只 RunCtx**）----
    //   ★ `available=false` 时 `path=null`、`stat` 一律 `{exists:false, error:"no_appdata"}`
    //     （⛔ 不"有但抛"：前置检查要能无 try/catch 地读结果对象）。
    if (ok) {
        Value appdata = qjs::newObject(ctx);
        ok = !appdata.isException();
        lift::ui::PluginCallHost* host = impl.call_host;
        const bool available = host != nullptr && host->appDataAvailable();
        if (ok) ok = defineReadOnly(ctx, appdata.raw(), "available", qjs::newBool(ctx, available));
        if (ok) {
            const std::string path = available ? host->appDataPath() : std::string();
            ok = defineReadOnly(ctx, appdata.raw(), "path",
                                path.empty() ? Value::null(ctx) : qjs::newString(ctx, path));
        }
        if (ok) ok = setFunction(ctx, appdata.raw(), "stat", jsCtxAppDataStat, 1, nullptr);
        if (ok) ok = defineReadOnly(ctx, obj.raw(), "appdata", std::move(appdata));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- patch = { available, reason?, lookup, group }（ADV 日文反查；**只 RunCtx**）----
    //   ★ 索引 = `dist/adv-overlay/**`（生成物；宿主按 `(script,pos)` 懒加载）。没给
    //     `--overlay-index` / 索引坏 ⇒ `available=false` + `lookup/group` 返回 undefined
    //     （⛔ 不崩、⛔ 不编 group）；参数类型错仍是 TypeError（与索引可用性无关）。
    //   ★ `reason` 只在有话说时给（不可用原因 / manifest 有 mismatch 的提示）—— d.ts 是可选项。
    if (ok) {
        Value patch = qjs::newObject(ctx);
        ok = !patch.isException();
        lift::ui::PluginCallHost* host = impl.call_host;
        const bool available = host != nullptr && host->patchAvailable();
        if (ok) ok = defineReadOnly(ctx, patch.raw(), "available", qjs::newBool(ctx, available));
        if (ok && host != nullptr) {
            const std::string reason = host->patchReason();
            if (!reason.empty()) {
                ok = defineReadOnly(ctx, patch.raw(), "reason", qjs::newString(ctx, reason));
            }
        }
        if (ok) ok = setFunction(ctx, patch.raw(), "lookup", jsCtxPatchLookup, 2, nullptr);
        if (ok) ok = setFunction(ctx, patch.raw(), "group", jsCtxPatchGroup, 2, nullptr);
        if (ok) ok = setFunction(ctx, patch.raw(), "layout", jsCtxPatchLayout, 0, nullptr);
        if (ok) ok = defineReadOnly(ctx, obj.raw(), "patch", std::move(patch));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- config = { available, domain(id) }（域式 JSON 配置；**RunCtx**）----
    //   ★ 插件叠层的经典回退 HUD 用同一个桥、同一份 JS 形状（`host.config`，D2）；
    //     ★ 2026-11-26 起 **`RenderCtx` 也有 `config`**（父级裁决；它是渲染面的四成员之一）——
    //     它与 `host.config` 复用**同一份** `makeConfigObject(impl, /*render=*/true)`。
    //   ★ 没有 `--appdata` ⇒ `available=false` 且 `domain()` 抛 `Error("no_appdata")`
    //     （⛔ 不做内存态：内建插件必须先看 `available` 再回退 params / 默认值）。
    //   ★ 域对象没有缓存：`domain(id)` 每次新建一个绑定同一 store 的对象（同一个 appdata 共享）。
    if (ok) {
        Value config = makeConfigObject(impl, /*render=*/false);
        if (config.isException()) {
            qjs::clearException(ctx);
            ok = false;
        } else {
            ok = defineReadOnly(ctx, obj.raw(), "config", std::move(config));
        }
    }
    // ---- profile = { available, begin, end, plugins, resetPlugins } ----
    // ★ per-plugin profile 的五个成员**恒装**（不按开关裁剪）：`buildRunCtx` 每次 start 才跑一次
    //   （不是热路径），而"关着时形状不同"会让错误不可读。关着时 `available=false` 且两个新方法
    //   抛 TypeError（⛔ 不返回 [] / 一片 0 —— 那是"所有插件都不耗时"的假结论）。
    if (ok) {
        Value profile = qjs::newObject(ctx);
        ok = !profile.isException();
        // `available` = **开关快照**（`Impl::profile_on` 是装载期定值；恒存在，关着时是 false 不是 undefined）。
        if (ok) ok = defineReadOnly(ctx, profile.raw(), "available", qjs::newBool(ctx, impl.profile_on));
        if (ok) ok = setFunction(ctx, profile.raw(), "begin", jsCtxProfileBegin, 1, nullptr);
        if (ok) ok = setFunction(ctx, profile.raw(), "end", jsCtxProfileEnd, 0, nullptr);
        if (ok) ok = setFunction(ctx, profile.raw(), "plugins", jsCtxProfilePlugins, 0, nullptr);
        if (ok) ok = setFunction(ctx, profile.raw(), "resetPlugins", jsCtxProfileReset, 0, nullptr);
        if (ok) ok = qjs::setProperty(ctx, obj.raw(), "profile", std::move(profile));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- params / fail / finish / quit / exit（RunCtx 的只读参数与四个出口）----
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "params", impl.plugin_params.dup());
    if (ok) ok = setFunction(ctx, obj.raw(), "fail", jsCtxFail, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "finish", jsCtxFinish, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "quit", jsCtxQuit, 1, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "exit", jsCtxExit, 2, nullptr);
    if (!ok) return false;
    *out = std::move(obj);
    return true;
}

// =======================================================================================
// `RenderCtx`（C2b）：**每帧新建**的值对象；成员 = `ui` / `draw` / `game` / `config`（**四个**）
//
// 合同：`docs/03-emulator/plugin-runtime.md` §4.4c（`render` 只画 / `onTrigger` 只改 UI 状态）/
//       §4.6（`render(ctx: RenderCtx)`）/ §5 C2（`plugin/ui-state` / `plugin/ui-draw`）。
// 裁决：`.tmp/plugin-runtime/c2-decisions.md` D-C2-3（不支持的 style 字段 ⇒ **TypeError**，
//       ⛔ 不静默忽略）、D-C2-6（`read.frameHash` 不安装）、D-C2-7（`run`/`dispatch` 留 C5）。
//
// ★ **成员表写死 = d.ts 的 `RenderCtx`**：
//   ⛔ 没有 `edit`/`input`（RunCtx 的写面；render 不做 guest 写）、`state`/`now`/`trigger`/
//   `fail`/`finish`/`quit`（Run 语境），也⛔ 没有 `read`/`params`/`log`/`profile`/
//   `sample`/`screenshot`（旧"八成员"口径已废）。
//   `plugin/render-surface` 用 `Object.keys(ctx)` 钉住**恰好**这四个成员（多一个也红）。
// ★ 渲染元素（Phase 1）挂在 `game` 上：`game.render(query?)` / `game.draws()` 是**方法**
//   （不进顶层键）⇒ 四成员不变。
// ★ S2：`profile` 是**render 专用**的一份（`begin/end` 都是 `void`；trampoline 判 `impl.current`），
//   与 RunCtx 的 `ctx.profile` 同形但**不复用**它的门（存下来的 RunCtx 仍被拒）。
// ★ S2：`game` 除 `localFrames()/mouse()` 两个方法外，还装经典 `game` 的只读 getter
//   （frame/fps/script/worst/click/hover/active）—— `hud.js` 迁到插件后读数必须逐字等价。
// ★ 数据面：`ui` 与 RunCtx **共用** `Impl::ui_data` / `ui_visible`（同一个 JS 对象 / 同一个集合）
//   ⇒ "onTrigger 写入、下一次 render 可见"与"render 内写入本帧后续可见"是同一条事实。
// ★ `draw` 只碰 `UiBuilder`（1280×720 参考系；z 序 = 调用顺序 —— `z` 恒 0、绘制序按 `seq`）。
//   每帧 clear 由宿主（present_sdl）做，⛔ 脚本没有 clear 入口。
// =======================================================================================

// 位置参数里的整数（`ctx.draw.rect/text` 的 x/y/w/h）：非数字 / 非有限 ⇒ false（调用方转 TypeError）。
// ★ 先判有限：`JS_ToInt32(NaN) == 0`（ECMAScript ToInt32 的定义）⇒ 静默变 0 是错。
bool readDrawInt(JSContext* ctx, JSValueConst v, const char* name, std::int32_t* out, std::string* why) {
    if (!JS_IsNumber(v)) {
        *why = std::string(name) + " 必须是数字";
        return false;
    }
    double d = 0.0;
    if (!qjs::toDouble(ctx, v, &d) || !std::isfinite(d)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 必须是有限数字";
        return false;
    }
    if (!qjs::toInt32(ctx, v, out)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 无法转成 32 位整数";
        return false;
    }
    return true;
}

// `Element` 里**没有表示**的 style 字段 ⇒ 响亮 TypeError（D-C2-3；⛔ 不静默忽略）。
// ★ false ⇒ **已经**抛了 TypeError（调用方直接 `return JS_EXCEPTION`）。
// ★ 为什么这条要存在：d.ts 已经声明了 `stroke/width/alpha/align`；静默忽略会让"声明与实现"
//   长期说谎，而且**没有症状**（画出来的东西少一圈描边，没人知道是宿主吞了还是插件没写）。
bool rejectUnsupportedStyle(JSContext* ctx, JSValueConst style, const char* const* blocked) {
    for (std::size_t i = 0; blocked[i] != nullptr; ++i) {
        Value v = qjs::getProperty(ctx, style, blocked[i]);
        if (v.isException()) {
            qjs::clearException(ctx);
            JS_ThrowTypeError(ctx, "ctx.draw: style.%s 读取失败", blocked[i]);
            return false;
        }
        if (!v.isUndefined()) {
            JS_ThrowTypeError(ctx, "ctx.draw: style.%s is not supported", blocked[i]);
            return false;
        }
    }
    return true;
}

// `stroke` / `width` / `alpha` 在**两种** style 上都没有表示；`align` 只在 text/measure 的
// `TextStyle` 里出现（d.ts 的 `DrawStyle` 没有它）。★ S2：`key` 只对 rect 有意义（命中区），
// 在 text/measure 上传它 ⇒ 同样响亮 TypeError。
// ★ C：`font` 只对 text/measure 有意义（选主 face）；在 rect 上传它 ⇒ 同样 TypeError
//   （d.ts 的 `DrawStyle.font` 对 rect 的"声明之外"用同一条边界处理，与 text 的 `key` 对称）。
const char* const kRectBlockedStyle[] = {"stroke", "width", "alpha", "font", nullptr};
const char* const kTextBlockedStyle[] = {"stroke", "width", "alpha", "align", "key", nullptr};

// `style.fill`（可选；缺省 = `dflt`）。★ 复用 `parseColor`（唯一色解析；⛔ 不写第二份）。
bool readStyleFill(JSContext* ctx, JSValueConst style, const Color& dflt, Color* out, std::string* why) {
    Value v = qjs::getProperty(ctx, style, "fill");
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = "style.fill 读取失败";
        return false;
    }
    return parseColor(ctx, v.raw(), dflt, out, why);
}

// `style.size`（可选；缺省 16；必须是**正**有限整数 —— 与 `ui.measure` 同一条边界）。
bool readStyleSize(JSContext* ctx, JSValueConst style, std::int32_t* out, std::string* why) {
    Value v = qjs::getProperty(ctx, style, "size");
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = "style.size 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        *out = 16;
        return true;
    }
    if (!v.isNumber()) {
        *why = "style.size 必须是数字";
        return false;
    }
    double d = 0.0;
    if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
        qjs::clearException(ctx);
        *why = "style.size 必须是有限数字";
        return false;
    }
    std::int32_t size = 0;
    if (!qjs::toInt32(ctx, v.raw(), &size)) {
        qjs::clearException(ctx);
        *why = "style.size 无法转成 32 位整数";
        return false;
    }
    if (size <= 0) {
        *why = "style.size 必须为正（参考像素）";
        return false;
    }
    *out = size;
    return true;
}

// `style.font`（可选；缺省 "std"）：`"std"` | `"host"` | `"jp"`（`"jp"` = `"std"` 的别名），
//   **未知值 / 非字符串 ⇒ TypeError**。
//   · `"std"`  = 标准 face（`--std-font` / 缺省查找）；UI / 插件绘制的缺省值；
//   · `"host"` = 宿主主 face（Amayui CN；与 GDI / 游戏文本同一份）；
//   · `"jp"`   = `"std"` 的旧名别名（现有 adv 插件不立刻坏）。
//   标准 face 未配置 / 文件坏了 ⇒ 宿主侧**退回 Host**（不崩，也不抛错 —— 环境问题，
//   ⛔ 不该让整帧 render 失败）。
//   ★ 严格判据：非字符串 / 其他字符串都**不接受**（与 `stroke`/`align` 的"声明之外不接受"同一条）。
bool readStyleFont(JSContext* ctx, JSValueConst style, lift::FontFace* out, std::string* why) {
    Value v = qjs::getProperty(ctx, style, "font");
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = "style.font 读取失败";
        return false;
    }
    if (v.isUndefined()) {
        *out = lift::FontFace::Std;
        return true;
    }
    if (!v.isString()) {
        *why = "style.font 必须是 \"std\" / \"host\" / \"jp\"";
        return false;
    }
    std::string text;
    if (!qjs::toString(ctx, v.raw(), &text)) {
        qjs::clearException(ctx);
        *why = "style.font 无法转成 UTF-8 字符串";
        return false;
    }
    if (text == "std" || text == "jp") {
        *out = lift::FontFace::Std;
        return true;
    }
    if (text == "host") {
        *out = lift::FontFace::Host;
        return true;
    }
    *why = "style.font 只能是 \"std\" / \"host\" / \"jp\"（收到 `" + text + "`）";
    return false;
}

// `ctx.draw.rect(x, y, w, h, style?)` → `UiBuilder::rect`（`style.fill` 映射；其余见上）。
JSValue jsCtxDrawRect(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->builder == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.draw.rect: 只能在 render() 内调用");
        }
        if (argc < 4) return JS_ThrowTypeError(ctx, "ctx.draw.rect(x, y, w, h, style?)");
        static const char* const kNames[4] = {"x", "y", "w", "h"};
        std::int32_t args[4] = {0, 0, 0, 0};
        std::string why;
        for (int i = 0; i < 4; ++i) {
            if (!readDrawInt(ctx, argv[i], kNames[i], &args[i], &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.rect: %s", why.c_str());
            }
        }
        Color fill{0, 0, 0, 255};
        std::string key;
        if (argc >= 5 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
            if (!JS_IsObject(argv[4])) return JS_ThrowTypeError(ctx, "ctx.draw.rect: style 必须是对象");
            if (!rejectUnsupportedStyle(ctx, argv[4], kRectBlockedStyle)) return JS_EXCEPTION;
            if (!readStyleFill(ctx, argv[4], Color{0, 0, 0, 255}, &fill, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.rect: %s", why.c_str());
            }
            // ★ S2：命中键（与 `ui.rect({key})` 同一个 `Element.key`）。非空 ⇒ 这条 Rect 是命中区
            //   （resolved rect = 命中区）；⛔ 不在宿主侧做按钮（外观 / 状态在 kit.js）。
            if (!readOptionalText(ctx, argv[4], "key", &key, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.rect: %s", why.c_str());
            }
        }
        // z 恒 0 ⇒ 绘制序 = 调用顺序（`drawsBefore`：z 升序、同 z 按 seq）。⛔ 不读 `style.z`
        // （d.ts 的 `DrawStyle` 没有它；声明之外的东西不接受、也不假装接受）。
        Element& element = impl->builder->rect(args[0], args[1], args[2], args[3], fill, 0);
        element.key = std::move(key);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.draw.rect: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.draw.text(x, y, text, style?)` → `UiBuilder::text`（`style.size`/`style.fill` 映射；
// `align`/`stroke`/`width`/`alpha` ⇒ TypeError）。
JSValue jsCtxDrawText(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->builder == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.draw.text: 只能在 render() 内调用");
        }
        if (argc < 3) return JS_ThrowTypeError(ctx, "ctx.draw.text(x, y, text, style?)");
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::string why;
        if (!readDrawInt(ctx, argv[0], "x", &x, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
        }
        if (!readDrawInt(ctx, argv[1], "y", &y, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
        }
        if (!JS_IsString(argv[2])) return JS_ThrowTypeError(ctx, "ctx.draw.text: text 必须是字符串");
        std::string text;
        if (!qjs::toString(ctx, argv[2], &text)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.draw.text: text 无法转成 UTF-8 字符串");
        }
        std::int32_t size = 16;
        Color color{255, 255, 255, 255};
        bool bold = false;
        lift::FontFace font_face = lift::FontFace::Std;
        if (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
            if (!JS_IsObject(argv[3])) return JS_ThrowTypeError(ctx, "ctx.draw.text: style 必须是对象");
            if (!rejectUnsupportedStyle(ctx, argv[3], kTextBlockedStyle)) return JS_EXCEPTION;
            if (!readStyleSize(ctx, argv[3], &size, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
            }
            if (!readStyleFill(ctx, argv[3], Color{255, 255, 255, 255}, &color, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
            }
            // ★ S2：`bold`（`TextStyle.bold`；缺省 false）。`kit.js` 的按钮标签是 14px bold ⇒
            //   与 `ui.text({bold})` 同一条渲染路径（否则 HUD 迁到插件后像素会变）。
            if (!readBool(ctx, argv[3], "bold", false, &bold, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
            }
            // ★ C：`style.font`（缺省 std；未知值 TypeError）→ `Element.font_face`。
            if (!readStyleFont(ctx, argv[3], &font_face, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.text: %s", why.c_str());
            }
        }
        Element& element = impl->builder->text(x, y, std::move(text), size, color, bold, 0);
        element.font_face = font_face;
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.draw.text: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.draw.measure(text, style?)` → 宿主字体度量 `{width, height}`。
// ★ **返回值键是 `width`/`height`**（d.ts；⛔ 不是 overlay 的 `ui.measure` 的 `{w,h}` —— 两套名字
//   是两个消费者，别合并）。
// ★ 没有 `FontEngine` ⇒ TypeError（⛔ 不返回 0 尺寸冒充可用；与 `ui.measure` 同一条）。
JSValue jsCtxDrawMeasure(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->builder == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: 只能在 render() 内调用");
        }
        if (impl->font == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: 宿主字体不可用（font == nullptr）");
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "ctx.draw.measure(text, style?)");
        if (!JS_IsString(argv[0])) return JS_ThrowTypeError(ctx, "ctx.draw.measure: text 必须是字符串");
        std::string text;
        if (!qjs::toString(ctx, argv[0], &text)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: text 无法转成 UTF-8 字符串");
        }
        std::int32_t size = 16;
        bool bold = false;
        lift::FontFace font_face = lift::FontFace::Std;
        std::string why;
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
            if (!JS_IsObject(argv[1])) return JS_ThrowTypeError(ctx, "ctx.draw.measure: style 必须是对象");
            if (!rejectUnsupportedStyle(ctx, argv[1], kTextBlockedStyle)) return JS_EXCEPTION;
            if (!readStyleSize(ctx, argv[1], &size, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.measure: %s", why.c_str());
            }
            // ★ S2 复审 minor 4：`bold` 会**真的**改宽度 / 高度 ⇒ ⛔ 不许静默按非粗体量字
            //   （D-C2-3 的同类病）。`fill` 不影响度量：接受但不用它。
            if (!readBool(ctx, argv[1], "bold", false, &bold, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.measure: %s", why.c_str());
            }
            // ★ C：`style.font`（与 `ctx.draw.text` 同一份解析；未知值 TypeError）。
            if (!readStyleFont(ctx, argv[1], &font_face, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.draw.measure: %s", why.c_str());
            }
        }
        int width = 0;
        int height = 0;
        std::string merr;
        if (!measureText(text, size, bold, *impl->font, &width, &height, &merr, font_face)) {
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: 宿主字体度量失败：%s", merr.c_str());
        }
        Value out = qjs::newObject(ctx);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: 结果对象写入失败");
        }
        if (!qjs::setProperty(ctx, out.raw(), "width", qjs::newInt32(ctx, width)) ||
            !qjs::setProperty(ctx, out.raw(), "height", qjs::newInt32(ctx, height))) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.draw.measure: 结果对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.draw.measure: 宿主异常（C++ exception at script boundary）");
    }
}

// ---------------------------------------------------------------------------------------
// `read.frames()` / `read.scriptPos()` / `game.localFrames()`：**唯一**来路 = `UiFrameReadings::frames`
// ★ 口径（与 overlay 的 `game.local_frames()` 同一条）：没有源 / 宿主报 err / 空表 ⇒ `undefined`
//   （⛔ 不编空数组、⛔ 不拿 frames[0] 冒充栈顶）。
// ---------------------------------------------------------------------------------------
bool renderFrameList(const UiFrameReadings& r, std::vector<UiFrameInfo>* out) {
    if (r.frames == nullptr) return false;
    std::string frame_err;
    *out = r.frames->localFrames(&frame_err);
    return frame_err.empty();
}

const UiFrameInfo* topRenderFrame(const std::vector<UiFrameInfo>& frames) {
    for (const UiFrameInfo& frame : frames) {
        if (frame.top) return &frame;
    }
    return nullptr;  // `cur` 不活动 ⇒ 这一刻没有执行点（⛔ 不拿 frames[0] 顶替）
}

// d.ts `FrameInfo` = `{ index, script, pos?, hash?, presented? }`：
//   · `index` ↔ 宿主槽号（`UiFrameInfo::slot`；README 的"index"就是玩家的槽号）；
//   · `pos` **只有**宿主给了值才装（非 top 帧没有执行点 ⇒ 缺键，⛔ 不拿 0 冒充）；
//   · `hash` / `presented` 在 runtime 里**没有源**（唯一实现是宿主的 `Presenter::lastHash`）
//     ⇒ **不安装**（C2 不编 0 / false；d.ts 保留可选声明 —— C4 的策略同 `read.frameHash`）。
Value makeRenderFrameObject(JSContext* ctx, const UiFrameInfo& frame) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    if (!setFrameProperty(ctx, obj.raw(), "index",
                          qjs::newInt64(ctx, static_cast<std::int64_t>(frame.slot))) ||
        !setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, frame.script)) ||
        // ★ S2：`top` = 当前执行点（`slot == cur`）—— 与经典 `game.local_frames()` 的 `top` **同一个
        //   布尔**。HUD 的 `script` 行只认 top 项（⛔ 不拿 frames[0] 冒充栈顶）；没有它，插件侧
        //   只能靠 `pos` 猜，而 top 帧在位置读不到时也没有 `pos`。
        !setFrameProperty(ctx, obj.raw(), "top", qjs::newBool(ctx, frame.top))) {
        return Value::exception(ctx);
    }
    if (frame.pos_ok &&
        !setFrameProperty(ctx, obj.raw(), "pos", qjs::newInt64(ctx, static_cast<std::int64_t>(frame.pos)))) {
        return Value::exception(ctx);
    }
    return obj;
}

bool appendRenderFrame(JSContext* ctx, JSValueConst arr, std::uint32_t index, const UiFrameInfo& frame) {
    Value item = makeRenderFrameObject(ctx, frame);
    if (item.isException()) {
        qjs::clearException(ctx);
        return false;
    }
    if (!setElement(ctx, arr, index, std::move(item))) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

Value makeRenderFramesArray(JSContext* ctx, const std::vector<UiFrameInfo>& frames) {
    Value arr = newArray(ctx);
    if (arr.isException()) return arr;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (!appendRenderFrame(ctx, arr.raw(), static_cast<std::uint32_t>(i), frames[i])) {
            return Value::exception(ctx);
        }
    }
    return arr;
}

JSValue jsCtxReadFrames(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        std::vector<UiFrameInfo> frames;
        if (!renderFrameList(*impl->current, &frames) || frames.empty()) return JS_UNDEFINED;
        Value arr = makeRenderFramesArray(ctx, frames);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.read.frames: 分配帧数组失败");
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.read.frames: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.read.scriptPos()`（d.ts `ScriptPos = {script, pos?, valid}`）：
//   · 没有源 / err / 空表 / **没有 top 帧** ⇒ `undefined`（⛔ 不编 `{script:"", pos:0}`）；
//   · 有 top 帧 ⇒ `script` + `valid`（= `pos_ok`）恒有；`pos` **只有**真的读到才装
//     （`valid:false` 时缺键 —— 需求单口径"不要当成 0"）。
JSValue jsCtxReadScriptPos(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        std::vector<UiFrameInfo> frames;
        if (!renderFrameList(*impl->current, &frames) || frames.empty()) return JS_UNDEFINED;
        const UiFrameInfo* top = topRenderFrame(frames);
        if (top == nullptr) return JS_UNDEFINED;
        Value obj = qjs::newObject(ctx);
        if (obj.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.read.scriptPos: 结果对象写入失败");
        }
        if (!setFrameProperty(ctx, obj.raw(), "script", qjs::newString(ctx, top->script)) ||
            !setFrameProperty(ctx, obj.raw(), "valid", qjs::newBool(ctx, top->pos_ok))) {
            return JS_ThrowTypeError(ctx, "ctx.read.scriptPos: 结果对象写入失败");
        }
        if (top->pos_ok &&
            !setFrameProperty(ctx, obj.raw(), "pos",
                              qjs::newInt64(ctx, static_cast<std::int64_t>(top->pos)))) {
            return JS_ThrowTypeError(ctx, "ctx.read.scriptPos: 结果对象写入失败");
        }
        return obj.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.read.scriptPos: 宿主异常（C++ exception at script boundary）");
    }
}

// `game.mouse()`（d.ts `GameRead.mouse()`）：**方法**（⛔ 不是 overlay 的 getter）；没有读数 ⇒ `undefined`。
// ★ C2b-2：三键电平**有读数源时**才安装 `buttons`（`setMouseButtons` 的唯一装配点）；没有源 ⇒
//   **缺键**（⛔ 不编 `{left:false,…}`：那会让"鼠标按着"与"没有源"长得一样）。
JSValue jsRenderGameMouse(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        const UiFrameReadings& r = *impl->current;
        if (!r.mouse_ok) return JS_UNDEFINED;
        Value obj = qjs::newObject(ctx);
        if (obj.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.mouse: 结果对象写入失败");
        }
        if (!qjs::setProperty(ctx, obj.raw(), "x", qjs::newInt32(ctx, r.mouse_x)) ||
            !qjs::setProperty(ctx, obj.raw(), "y", qjs::newInt32(ctx, r.mouse_y))) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.mouse: 结果对象写入失败");
        }
        if (!setMouseButtons(ctx, obj.raw(), r)) {
            return JS_ThrowTypeError(ctx, "game.mouse: buttons 写入失败");
        }
        return obj.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game.mouse: 宿主异常（C++ exception at script boundary）");
    }
}

// `game.localFrames()`（d.ts 的**方法**；与 `read.frames()` 同一份载荷、同一个"没有源 ⇒ undefined"）。
JSValue jsRenderGameLocalFrames(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/,
                                JSValueConst* /*argv*/) {
    try {
        const Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        std::vector<UiFrameInfo> frames;
        if (!renderFrameList(*impl->current, &frames) || frames.empty()) return JS_UNDEFINED;
        Value arr = makeRenderFramesArray(ctx, frames);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "game.localFrames: 分配帧数组失败");
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "game.localFrames: 宿主异常（C++ exception at script boundary）");
    }
}

// 组一个 `RenderCtx`（**每帧新建**）。成功 ⇒ `*out` 有值；失败 ⇒ false（异常已取走/清掉）。
bool buildRenderCtx(Impl& impl, Value* out) {
    JSContext* ctx = impl.ctx;
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) {
        qjs::clearException(ctx);
        return false;
    }
    bool ok = true;
    // ---- ui（读写；数据面与 RunCtx 共用 `Impl::ui_data` / `ui_visible`）----
    if (ok) {
        Value ui = makeUiObject(impl);
        if (ui.isException()) {
            qjs::clearException(ctx);
            ok = false;
        } else {
            ok = qjs::setProperty(ctx, obj.raw(), "ui", std::move(ui));
        }
        if (!ok) qjs::clearException(ctx);
    }
    // ---- draw = { rect, text, measure } ----
    if (ok) {
        Value draw = qjs::newObject(ctx);
        ok = !draw.isException();
        if (ok) ok = setFunction(ctx, draw.raw(), "rect", jsCtxDrawRect, 4, nullptr);
        if (ok) ok = setFunction(ctx, draw.raw(), "text", jsCtxDrawText, 3, nullptr);
        if (ok) ok = setFunction(ctx, draw.raw(), "measure", jsCtxDrawMeasure, 1, nullptr);
        if (ok) ok = qjs::setProperty(ctx, obj.raw(), "draw", std::move(draw));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- game = { localFrames(), mouse(), frame/fps/script/worst/click/hover/active } ----
    //   ★ S2：`hud.js` 迁到插件后要**同一份读数**（行序 / 文案 / 交互不能变）⇒ 把经典 `game` 的
    //     只读 getter 也装到 `ctx.game` 上（**同一个** `jsGameProperty` 实现、同一份 `impl.current`）。
    //     `mouse` 仍是**方法**（插件契约；经典的是 getter），`localFrames` 沿用方法名。
    //   ★ 读数没有值 ⇒ `undefined`（⛔ 不编 0 / 空对象），与经典 `game.*` 逐条同口径。
    if (ok) {
        Value game = qjs::newObject(ctx);
        ok = !game.isException();
        if (ok) ok = setFunction(ctx, game.raw(), "localFrames", jsRenderGameLocalFrames, 0, nullptr);
        if (ok) ok = setFunction(ctx, game.raw(), "mouse", jsRenderGameMouse, 0, nullptr);
        // ★ `render(query?)`：本帧**渲染元素**（已 join；`UiFrameReadings::render` 的唯一消费点）。
        //   `draws()`：本帧**原始 sprite facts**（诊断 / 不需要 key 的插件）。
        //   两者都是方法（按需取），⛔ 不注册成 getter、⛔ 不进 `RenderCtx` 顶层键（仍四成员）。
        if (ok) ok = setFunction(ctx, game.raw(), "render", jsRenderGameRender, 1, nullptr);
        if (ok) ok = setFunction(ctx, game.raw(), "draws", jsGameDraws, 0, nullptr);
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "frame", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Frame), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "fps", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Fps), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "script", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Script), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "worst", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Worst), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "click", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Click), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "hover", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Hover), nullptr);
        }
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "active", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::Active), nullptr);
        }
        // ★ D4：F9 的按下沿计数（`ctx.game.overlayKeySeq`；与经典 `game.overlayKeySeq` 同一个
        //   `jsGameProperty` / 同一份 readings；无源 ⇒ undefined）。
        if (ok) {
            ok = defineGetterOnly(ctx, game.raw(), "overlayKeySeq", nullptr, jsGameProperty,
                                  static_cast<int>(GameProp::OverlayKeySeq), nullptr);
        }
        if (ok) ok = qjs::setProperty(ctx, obj.raw(), "game", std::move(game));
        if (!ok) qjs::clearException(ctx);
    }
    // ---- config = { available, domain(id) } ----
    //   ★ **复用**经典 `host.config` 那一份 `makeConfigObject(impl, /*render=*/true)`：同一份
    //     校验 / 转换 / 回执（⛔ 不复制第二套）。门也同 `host.config`：config / domain 对象带
    //     `__render`，`configCall` 要求 `impl.current` + `builder` 非空 ⇒ 出 render 再调
    //     `domain()/get()/…` 一律 TypeError（存下 ctx 跨帧用也不行）。
    //   ★ 没有桥 / 没有 `--appdata` ⇒ `available=false`（⛔ 不是缺成员）。
    if (ok) {
        Value config = makeConfigObject(impl, /*render=*/true);
        if (config.isException()) {
            qjs::clearException(ctx);
            ok = false;
        } else {
            ok = defineReadOnly(ctx, obj.raw(), "config", std::move(config));
        }
    }
    if (!ok) return false;
    *out = std::move(obj);
    return true;
}

// =======================================================================================
// `ctx.*` 的 trampoline（每个都：取 impl → 判装配 → catch(...)）
// =======================================================================================

// ★ S2c-2：`tickRefOf` 定义在 Tick 那一节（本函数之后）⇒ 前置声明（`Tick` 的
//   `edit/input` 公共壳里先查 stale，再进宿主方法）。
TickRef* tickRefOf(JSContext* ctx, JSValueConst obj, Impl* impl);

// ★ S2c-2：`Tick.edit.global.set` 的门 = `tickRefOf`（这一拍没 stale）+ `host->editAttached()`
//   （**装配**，不含 `in_callback_`）。P0 起 Run 侧控制面
//   （`fail` / `finish` / `quit` / `profile` / `config` / `once` / `at` / `task` / `delay`）走的是
//   `in_run_entry`（tick 里**允许**），与写面正交 ⇒ 写只能走 `tick.edit` / `tick.input` / `tick.patch`。
bool tickStaleError(JSContext* ctx, JSValueConst this_val, Impl* impl, const char* fn) {
    if (impl == nullptr || tickRefOf(ctx, this_val, impl) == nullptr) {
        JS_ThrowPlainError(ctx, "%s: 这个 Tick 已过期（stale_tick：Tick 只在产生它的那次入口内有效）",
                           fn);
        return true;
    }
    return false;
}

JSValue editGlobalSetTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        const char* api = "tick.edit.global.set";
        if (tickStaleError(ctx, this_val, impl, api)) return JS_EXCEPTION;
        if (host == nullptr || !host->editAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 EditSink（⛔ 不静默 no-op）", api);
        }
        if (argc < 3) return JS_ThrowTypeError(ctx, "%s(kind, id, value)", api);
        lift::GlobalKind kind = lift::GlobalKind::Int;
        std::string why;
        if (!parseGlobalKindArg(ctx, argv[0], &kind, &why)) return JS_ThrowTypeError(ctx, "%s: %s", api, why.c_str());
        std::int64_t id = 0;
        double d = 0.0;
        if (!qjs::toDouble(ctx, argv[1], &d) || !std::isfinite(d)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: id 必须是数字", api);
        }
        id = static_cast<std::int64_t>(d);
        if (id < 0 || id > 0xFFFFFFFFll) {
            return JS_ThrowTypeError(ctx, "%s: id 越界（0..0xFFFFFFFF）", api);
        }
        lift::GlobalValue value;
        value.kind = kind;
        if (kind == lift::GlobalKind::Float) {
            if (!qjs::toDouble(ctx, argv[2], &value.f64) || !std::isfinite(value.f64)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: float 值必须是有限数字", api);
            }
        } else if (kind == lift::GlobalKind::String) {
            // ★ POC：string 的**记录级**写（容量 / SSO 两态 / grow）在宿主 `writeGlobalString` 里；
            //   这里只把 JS 字符串按 UTF-8 交下去（宿主内部再按 CP932 编进记录）。
            //   ⛔ 不接受数字隐式转串（d.ts 的 `GlobalValue<"string">` = string）。
            if (!JS_IsString(argv[2])) {
                return JS_ThrowTypeError(ctx, "%s: string 值必须是字符串", api);
            }
            if (!qjs::toString(ctx, argv[2], &value.text)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: string 值无法转成 UTF-8", api);
            }
        } else {
            std::uint32_t u = 0;
            if (!qjs::toUint32(ctx, argv[2], &u)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: int/uint 值必须是数字", api);
            }
            value.u32 = u;
        }
        const char* code = nullptr;
        const bool accepted = host->editGlobalSet(kind, static_cast<std::uint32_t>(id), value, &code);
        // Edit 是**立即**的：accepted = applied ⇒ receipt 里两者同值（⛔ 不是"排队成功"）。
        Value out = makeReceiptObject(ctx, accepted, false, accepted, code, 0, 0);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.edit.global.set");
    }
}

JSValue jsTickEditGlobalSet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return editGlobalSetTrampoline(ctx, this_val, argc, argv);
}

// ★ `tick.edit.local.set(index, value)` —— 写**当前 tick 那一拍**当前帧的 int local：
//   **持久、不还原、只当前帧**（与 `tick.patch` 的 one-shot 相反）。门 = stale Tick + 宿主来路；
//   `index` / `value` 是结构错 ⇒ TypeError；宿主侧失败 ⇒ 回执 `{accepted:false,applied:false,code}`
//   （`not_hit` / `bad_target` / `no_key`，由 `instr_hook` 给词）。
JSValue editLocalSetTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        const char* api = "tick.edit.local.set";
        if (tickStaleError(ctx, this_val, impl, api)) return JS_EXCEPTION;
        if (host == nullptr) {
            return JS_ThrowTypeError(ctx, "%s: 不在插件上下文里（没有宿主来路）", api);
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "%s(index, value)", api);
        // ★ 与 `tick.local.*` / `where` 同一套严格整数口径（有限、整数、⛔ 不截断小数）。
        std::string why;
        std::uint32_t index = 0;
        Value index_v(ctx, JS_DupValue(ctx, argv[0]));
        if (!readAtWhereU32(ctx, index_v, "index", 0.0, 4294967295.0, &index, &why)) {
            return JS_ThrowTypeError(ctx, "%s: %s", api, why.c_str());
        }
        // value 走 `int/uint` global 同一个数值口径（`ToUint32`：-1 → 0xFFFFFFFF），
        // 但**先判是数字** ⇒ 字符串不会被隐式转换。
        if (!JS_IsNumber(argv[1])) {
            return JS_ThrowTypeError(ctx, "%s: value 必须是数字", api);
        }
        std::uint32_t value = 0;
        if (!qjs::toUint32(ctx, argv[1], &value)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: value 必须是数字", api);
        }
        const char* code = nullptr;
        const bool ok = host->editLocalSet(index, value, &code);
        // 持久写是**立即**的：accepted = applied（⛔ 不是"排队成功"）；回执形状与 global 同。
        Value out = makeReceiptObject(ctx, ok, false, ok, code, 0, 0);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.edit.local.set");
    }
}

JSValue jsTickEditLocalSet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return editLocalSetTrampoline(ctx, this_val, argc, argv);
}

// =====================================================================================

// =====================================================================================
// S2b · `ctx.once(where, { timeoutMs })` → `Promise<InstrTick>`
//
// 语义（父级裁决，写死）：
//   · `where` = **与 `ctx.at` 完全相同的五种形态**（共用 `readAtWhere`）：
//     `{script,pos}` · `{script,lo,hi}`（`[lo,hi)`）· `{script}` · `{opcode}` · `{script,opcode}`。
//     ★ `{script}` 的语义 = **该脚本下一条指令**（整本脚本第一条命中即 resolve）—— 它替代 v1
//       `atReadPoint("any")` 的"下一拍采样"（save 翻页链用它重读页号；频率是脚本指令而非读点）。
//   · `timeoutMs` **必填且 > 0**（缺省 / 非法 ⇒ TypeError）：与 v1 `AtReadPoint.max_fires` 一样
//     "不给你一个永不结束的等待"；
//   · 命中 ⇒ resolve 一个**与 `ctx.at` 同形**的只读 Tick（`makeTickObject` 的唯一实现）；
//   · 超时 = **失败截止**：`pump()` 里先 reject（让 `catch` 在同一个泵里 drain 到、可以 `log`），
//     随后宿主 `fail("once-timeout", …)` —— 即使 rejection 被 catch 也照样 fail Run。
//   · 门 = **Run 侧入口**（`runSideAllowed`：Run 回调 / task continuation / 泵）；render 里仍 TypeError。
// ★ 实现 = 一条**临时** instr hook（owner = 本 Run；S0 的 owner 收口会自动清）+ `Impl::onces` 的一行账。
//   ⛔ 没有独立 timer：到期判定只发生在既有泵（`PluginScript::pump`，读点 / render 边界）。
// =====================================================================================
JSValue jsCtxOnce(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.once: 只用于 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "ctx.once(where, { timeoutMs })");
        if (!JS_IsObject(argv[1])) {
            return JS_ThrowTypeError(ctx, "ctx.once: opts 必须是 { timeoutMs }（timeoutMs 必填且 > 0）");
        }
        std::string why;
        lift::InstrHookWhere where;
        if (!readAtWhere(ctx, argv[0], &where, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.once: %s", why.c_str());
        }
        std::int64_t timeout = 0;
        if (!readPluginInt(ctx, argv[1], "timeoutMs", true, 0, &timeout, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.once: %s", why.c_str());
        }
        if (timeout <= 0) {
            return JS_ThrowTypeError(
                ctx, "ctx.once: opts.timeoutMs 必填且 > 0（0 / 缺省 = 不允许永不结束的等待）");
        }
        const std::uint64_t now_ns = steadyNowNs();
        const std::uint64_t timeout_u = static_cast<std::uint64_t>(timeout);
        if (timeout_u > (std::numeric_limits<std::uint64_t>::max() - now_ns) / 1'000'000ull) {
            return JS_ThrowTypeError(ctx, "ctx.once: opts.timeoutMs 过大（deadline 溢出）");
        }
        const std::uint64_t timeout_ns = timeout_u * 1'000'000ull;

        // ★ S3（复审）：**先建 Promise 再注册 hook**。失败路径都必须**返回 Promise**（类型面是
        //   `Promise<Tick>`；⛔ 不返回 undefined 让调用方 `await` 到 undefined）。反过来（先
        //   `instrHookAddEx`）时 Promise 创建失败会让那条临时 hook 泄漏（Run 收口前一直挂在表里、
        //   `instrHookList()` 可见、hits 会涨）。注册失败 ⇒ 已拒绝的 promise（宿主已打过一行 error
        //   点名 code）；它不会自己 fail Run（除非调用方 await 的 task 抛）。
        JSValue funcs[2] = {JS_UNDEFINED, JS_UNDEFINED};
        Value promise(ctx, JS_NewPromiseCapability(ctx, funcs));
        if (promise.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.once: Promise 创建失败");
        }
        Value resolve_fn(ctx, funcs[0]);
        Value reject_fn(ctx, funcs[1]);
        const char* code = nullptr;
        // ★ S2c：once 的临时 hook 走 `instrHookAddWhere(..., Once)` —— **不再**走 v1 的 `(script,pos)`
        //   共用 `(script,pos)` 去重（那是 v1 的已发布语义；once 是新面，同点共存是它的用法）。
        // ★ P0：`where` 直接来自 `readAtWhere`（五种形态与 `ctx.at` 逐条一致）⇒ `{script}` 的
        //   "下一条指令"就是 Script 形态的第一次命中。
        const std::uint32_t handle =
            host->instrHookAddWhere(where, lift::InstrHookKind::Once, &code);
        if (handle == 0) {
            rejectOnceValue(ctx, reject_fn.raw(),
                            std::string("ctx.once: 注册失败（") + (code != nullptr ? code : "unknown") + "）");
            return promise.take();
        }
        // ★ deadline 用**墙钟**（见 `OnceEntry`）；与 2 ms 的 CPU 预算窗不同源。
        OnceEntry entry;
        entry.handle = handle;
        entry.promise = promise.dup();
        entry.resolve = std::move(resolve_fn);
        entry.reject = std::move(reject_fn);
        entry.deadline_ns = now_ns + timeout_ns;
        entry.serial = impl->next_once_serial++;
        entry.where = where;
        entry.timeout_ms = static_cast<std::uint32_t>(timeout);
        try {
            impl->onces[handle] = std::move(entry);
        } catch (...) {
            // 入账失败（分配失败）⇒ 不许留下"已装 hook、没有账"的幽灵条目。
            lift::instrHookRemove(handle);
            throw;
        }
        return promise.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.once: 宿主异常（C++ exception at script boundary）");
    }
}

// =====================================================================================
// P0 · `ctx.delay(ms)` → `Promise<void>`（**墙钟**；NON-DIFFABLE）
//
// 语义（父级裁决，写死）：
//   · `ms` **必填 / 整数 / `0 <= ms <= 24h`**（越界 / 小数 / 非数字 ⇒ TypeError；⛔ 不截断、不 toString）；
//   · 返回 `Promise<void>`；**不是 trigger、不 fail Run**（到点只是 resolve）；
//   · 由**既有泵**推进（读点 / render 入口的 `pumpImpl`）——⛔ 没有独立 timer；`hasPendingWork` 计入
//     它 ⇒ 等待期间 Run 保持存活（`run=waiting`）；
//   · Run 收口时整表清掉（`PluginScript::onRunClosed`）：**不 resolve、也不再跑 JS**；
//   · 门 = **Run 侧入口**（`runSideAllowed`）；render 里 TypeError。
// ★ NON-DIFFABLE：墙钟延迟随机器 / 负载变化，⛔ 不作为 A/B 或指纹判据（只用于"等一拍"的脚本逻辑）。
// =====================================================================================
JSValue jsCtxDelay(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.delay: 只用于 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "ctx.delay(ms): ms 必填（0..86400000）");
        std::uint32_t ms = 0;
        std::string why;
        {
            Value ms_v(ctx, JS_DupValue(ctx, argv[0]));
            // ★ 与 `where` 的整数口径同一个（`readAtWhereU32`：必须是有限整数、⛔ 不截断小数）。
            if (!readAtWhereU32(ctx, ms_v, "delay.ms", 0.0, 86400000.0, &ms, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.delay: %s（0..86400000 = 24h）", why.c_str());
            }
        }
        const std::uint64_t now_ns = steadyNowNs();
        const std::uint64_t ns = static_cast<std::uint64_t>(ms) * 1'000'000ull;
        JSValue funcs[2] = {JS_UNDEFINED, JS_UNDEFINED};
        Value promise(ctx, JS_NewPromiseCapability(ctx, funcs));
        if (promise.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.delay: Promise 创建失败");
        }
        Value resolve_fn(ctx, funcs[0]);
        Value reject_fn(ctx, funcs[1]);  // delay 不会 reject；这一份立刻释放（只留 resolve）。
        const std::uint32_t serial = impl->next_delay_serial++;
        DelayEntry entry;
        entry.serial = serial;
        entry.resolve = std::move(resolve_fn);
        entry.deadline_ns = now_ns + ns;
        entry.ms = ms;
        impl->delays.emplace(serial, std::move(entry));
        return promise.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.delay: 宿主异常（C++ exception at script boundary）");
    }
}

// =====================================================================================
// S2b · `ctx.task(async (ctx) => …)`：登记一个协程（返回 Promise 是**要求**，不是返回值）
//
// ★ 门 = **Run 侧入口**（`runSideAllowed`）：Run 回调 / task continuation / 泵里都可以；
//   render 里 `in_run_entry == false` ⇒ TypeError。★ `current_run_ctx` 仍只在 `call()` 入口内有效
//   ⇒ 在 continuation 里再 `ctx.task(...)` 会因"没有当前 RunCtx"报 TypeError（本轮不改这条）；
//   `ctx.once` / `ctx.at` / `ctx.delay` 不需要 `current_run_ctx`，所以 continuation 里可用。
// ★ 传的是**当前 RunCtx**（`call()` 里造的那个对象，存进 `Impl::current_run_ctx`）：同一个
//   `now` 快照 / 同一个 `state`；⛔ 不做第二个 ctx（那会让 per-Run 语义分叉）。
// =====================================================================================
JSValue jsCtxTask(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        // ★ P0：门 = Run 侧入口（与 `once` / `at` / `delay` 同一条）。
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.task: 只用于 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.task(fn): fn 必须是 async 函数");
        }
        if (!impl->current_run_ctx.ok() || impl->current_run_ctx.isUndefined()) {
            return JS_ThrowTypeError(ctx, "ctx.task: 没有当前 RunCtx（宿主实现错误）");
        }
        Value ctx_obj = impl->current_run_ctx.dup();
        JSValueConst args[1] = {ctx_obj.raw()};
        Value ret(ctx, JS_Call(ctx, argv[0], JS_UNDEFINED, 1, args));
        if (ret.isException()) return ret.take();  // 同步抛错原样回给用户 JS（runCallback 会取走）
        if (!JS_IsPromise(ret.raw())) {
            return JS_ThrowTypeError(ctx, "ctx.task(fn): fn 必须返回 Promise（async 函数）");
        }
        // ★ 去重 / 顺序无关：同一个 Promise 登记两次只算一个（严格的 `===`，对象身份）。
        for (const Value& existing : impl->tasks) {
            if (JS_IsStrictEqual(ctx, existing.raw(), ret.raw())) return JS_UNDEFINED;
        }
        impl->tasks.push_back(std::move(ret));
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.task: 宿主异常（C++ exception at script boundary）");
    }
}

// =====================================================================================
// S2c · `ctx.at(where, (tick, next) => …)` / `ctx.off(handle)`
//
// 语义（父级裁决，写死）：
//   · 每条订阅 = 一条 runtime Entry（各自 handle、同一个 owner）⇒ 同点多订阅不互斥；
//   · 同一次派发里按注册序（= handle 升序）跑成**一条链**：handler 调 `next()` 继续，不调 = 截断；
//     `next()` 二次 = 幂等；链外调 `next()`（存起来 / await 之后）⇒ 抛 `next_outside_chain`；
//   · 返回订阅 id（> 0）；`no_injection` ⇒ `undefined` + 宿主一行**响亮** error；形状错 ⇒ TypeError；
//   · 门 = **Run 侧入口**（`runSideAllowed`：Run 回调 / task continuation / 泵）；render 里 TypeError；
//   · 每条订阅让 Run **保持存活**（`hasPendingWork`）⇒ 要收口就 `ctx.off(id)` / `finish` / `quit`；
//   · handler 抛错 / 超预算 ⇒ **撤整条订阅**（否则留下"永远不跑、却算 Run 存活"的僵尸）+
//     一行 error（`at #N hit #M`）+ 截断链；**不 fail Run**。
//
// ★ S2c-2：JS 面放开**五种**形状（与 `instrHookAddEx` / `matchEntry` 逐条一致）：
//   `{script,pos}` · `{script,lo,hi}`（`[lo,hi)`）· `{script}`（整本脚本 · ⚠ 每拍命中）·
//   `{opcode}`（全脚本）· `{script,opcode}`（该脚本内的该 opcode）。
//   ⛔ 不做"模糊推断"：同时给 pos 与 lo/hi / pos 与 opcode / 缺 script 又缺 opcode（`{}`）⇒ TypeError；
//   ⛔ 不开放 `{pos}`（全局按位置 = 需求没列、且太危险）。
//   ★ 类型面同样严格：`script` 必须是**字符串**（不 toString 数字）、整数不许带小数（v1 的
//     `readPluginInt` 会截断 —— 那是已发布语义，v2 新面用更严的判据，见复审 F10）。
// =====================================================================================

/**
 * 读一个 `where` 字段：**键不存在** ⇒ `present=false`；键存在但值是 `null` / `undefined` ⇒
 * `bad_where`（返回 false + `why`）；读失败 ⇒ 返回 false。
 *
 * ★ S2c-2 复审 F1：`null` / `undefined` **不是**"没给"。把两者混为一谈会让
 *   `{script, pos: undefined}` 静默退化成 `{script}` 整本脚本订阅（每拍命中、每拍一个 Tick ——
 *   成本面最大的形态），且**没有任何症状**。判据因此是"键在不在"，不是"值空不空"。
 */
bool readAtWhereField(JSContext* ctx, JSValueConst obj, const char* name, bool* present, Value* out,
                      std::string* why) {
    Value v = qjs::getProperty(ctx, obj, name);
    if (v.isException()) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 读取失败";
        return false;
    }
    if (v.isUndefined() || v.isNull()) {
        const JSAtom atom = JS_NewAtom(ctx, name);
        if (atom == JS_ATOM_NULL) {
            *why = std::string(name) + " 读取失败";
            return false;
        }
        const int has = JS_HasProperty(ctx, obj, atom);
        JS_FreeAtom(ctx, atom);
        if (has < 0) {
            qjs::clearException(ctx);
            *why = std::string(name) + " 读取失败";
            return false;
        }
        if (has != 0) {
            *why = std::string("where.") + name + (v.isNull() ? " 是 null" : " 是 undefined") +
                   "（键存在但值为空；不要这个条件就**省略**这个键 —— ⛔ 不把 null/undefined 当没给）";
            return false;
        }
        *present = false;
        return true;
    }
    *present = true;
    *out = std::move(v);
    return true;
}

/** 严格整数（⛔ 不截断小数，⛔ 不 toString）：落在 `[lo, hi]` 闭区间内。 */
bool readAtWhereU32(JSContext* ctx, const Value& v, const char* name, double lo, double hi,
                    std::uint32_t* out, std::string* why) {
    if (!v.isNumber()) {
        *why = std::string(name) + " 必须是数字";
        return false;
    }
    double d = 0.0;
    if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
        qjs::clearException(ctx);
        *why = std::string(name) + " 必须是有限数字";
        return false;
    }
    if (d < lo || d > hi) {
        char range[64];
        std::snprintf(range, sizeof(range), "（%g..%g）", lo, hi);
        *why = std::string(name) + " 超出范围" + range;
        return false;
    }
    if (d != std::floor(d)) {
        *why = std::string(name) + " 必须是整数（不截断小数）";
        return false;
    }
    *out = static_cast<std::uint32_t>(d);
    return true;
}

/** `where` 的形状校验（S2c-2 的五种形态；非法 ⇒ false + 点名原因的 `why`）。 */
bool readAtWhere(JSContext* ctx, JSValueConst obj, lift::InstrHookWhere* out, std::string* why) {
    if (!JS_IsObject(obj)) {
        *why =
            "where 必须是对象：{script,pos} / {script,lo,hi} / {script} / {opcode} / {script,opcode}";
        return false;
    }
    Value script_v;
    Value pos_v;
    Value lo_v;
    Value hi_v;
    Value opcode_v;
    bool has_script = false;
    bool has_pos = false;
    bool has_lo = false;
    bool has_hi = false;
    bool has_opcode = false;
    if (!readAtWhereField(ctx, obj, "script", &has_script, &script_v, why)) return false;
    if (!readAtWhereField(ctx, obj, "pos", &has_pos, &pos_v, why)) return false;
    if (!readAtWhereField(ctx, obj, "lo", &has_lo, &lo_v, why)) return false;
    if (!readAtWhereField(ctx, obj, "hi", &has_hi, &hi_v, why)) return false;
    if (!readAtWhereField(ctx, obj, "opcode", &has_opcode, &opcode_v, why)) return false;

    // ⛔ 不做模糊推断：`lo`/`hi` 必须成对；`pos` 不能与 `lo/hi` 或 `opcode` 同时给。
    if (has_lo != has_hi) {
        *why = "where.lo 与 where.hi 必须成对出现（[lo,hi)）";
        return false;
    }
    if (has_pos && (has_lo || has_opcode)) {
        *why = "where 一次只能给一种匹配条件（pos / lo+hi / opcode），⛔ 不做模糊推断";
        return false;
    }
    if (has_lo && has_opcode) {
        *why = "where 一次只能给一种匹配条件（pos / lo+hi / opcode），⛔ 不做模糊推断";
        return false;
    }
    if (!has_script && !has_pos && !has_lo && !has_opcode) {
        *why = "where 不能是空对象（至少要给 script / pos / lo+hi / opcode）";
        return false;
    }

    std::string script;
    if (has_script) {
        if (!script_v.isString()) {
            *why = "where.script 必须是字符串（marker 文件名，如 \"FIELD.BIN\"）";
            return false;
        }
        if (!qjs::toString(ctx, script_v.raw(), &script)) {
            qjs::clearException(ctx);
            *why = "where.script 无法转成 UTF-8 字符串";
            return false;
        }
        if (script.empty()) {
            *why = "where.script 必须非空（marker 文件名，如 \"FIELD.BIN\"）";
            return false;
        }
    }

    if (has_pos) {
        if (!has_script) {
            *why = "where.pos 必须与 script 一起给（⛔ 不支持全局按位置命中）";
            return false;
        }
        std::uint32_t pos = 0;
        if (!readAtWhereU32(ctx, pos_v, "where.pos", 1.0, 4294967295.0, &pos, why)) return false;
        out->form = lift::InstrHookForm::Pos;
        out->script = script;
        out->pos = pos;
        return true;
    }
    if (has_lo) {
        if (!has_script) {
            *why = "where.lo/hi 必须与 script 一起给（⛔ 不支持全局按位置命中）";
            return false;
        }
        std::uint32_t lo = 0;
        std::uint32_t hi = 0;
        if (!readAtWhereU32(ctx, lo_v, "where.lo", 0.0, 4294967295.0, &lo, why)) return false;
        if (!readAtWhereU32(ctx, hi_v, "where.hi", 1.0, 4294967295.0, &hi, why)) return false;
        if (lo >= hi) {
            *why = "where.lo 必须小于 where.hi（区间是 [lo,hi)）";
            return false;
        }
        out->form = lift::InstrHookForm::Range;
        out->script = script;
        out->lo = lo;
        out->hi = hi;
        return true;
    }
    if (has_opcode) {
        std::uint32_t opcode = 0;
        // ★ 0 是**接受**的（plan §待核 2 的建议：0 可能是真实 opcode；不像 pos 的 0 是"没给"）。
        if (!readAtWhereU32(ctx, opcode_v, "where.opcode", 0.0, 4294967295.0, &opcode, why)) {
            return false;
        }
        out->form = lift::InstrHookForm::Opcode;
        out->script = script;  // 空 = 全局 opcode；非空 = `{script,opcode}`
        out->opcode = opcode;
        return true;
    }
    // 只剩 `{script}`：整本脚本的每条指令。
    out->form = lift::InstrHookForm::Script;
    out->script = script;
    return true;
}

/** `at #N` 的 where 描述（与宿主日志同一形状；只给诊断唯一性用）。 */
std::string describeAtWhere(const lift::InstrHookWhere& where) {
    char lo_hex[16];
    char hi_hex[16];
    char pos_hex[16];
    char op_hex[16];
    std::snprintf(lo_hex, sizeof(lo_hex), "0x%X", where.lo);
    std::snprintf(hi_hex, sizeof(hi_hex), "0x%X", where.hi);
    std::snprintf(pos_hex, sizeof(pos_hex), "0x%X", where.pos);
    std::snprintf(op_hex, sizeof(op_hex), "0x%X", where.opcode);
    switch (where.form) {
        case lift::InstrHookForm::Pos:
            return "script=" + where.script + " pos=" + pos_hex;
        case lift::InstrHookForm::Range:
            return "script=" + where.script + " range=[" + lo_hex + "," + hi_hex + ")";
        case lift::InstrHookForm::Script:
            return "script=" + where.script;
        case lift::InstrHookForm::Opcode:
            return where.script.empty() ? std::string("opcode=") + op_hex
                                        : "script=" + where.script + " opcode=" + op_hex;
    }
    return "?";
}

// =====================================================================================
// P1-fix S2 · `ctx.waitAny(arms, { timeoutMs })` → `Promise<{ index, tick }>`
//
// 语义（父级裁决，写死）：
//   · `arms` = **至少 1 条** `AtWhere`（与 `ctx.at` / `ctx.once` 同一个 `readAtWhere`，五种形态）；
//     形状非法 / 空数组 ⇒ **TypeError**（⛔ 不返回一个永远不会 settle 的 Promise）；
//   · 返回 `Promise<{ index, tick }>`：`index` = 第几条臂（注册序），`tick` = 命中那一拍的 Tick
//     （与 `ctx.once` 的 Tick 同形；它的临时条目已结算 ⇒ `tick.patch` 回执 `once_tick`）；
//   · **第一条命中胜出**（同一次派发里按注册序），其余臂的临时 hook **立刻撤掉**（不留 pending）；
//   · `timeoutMs` **必填且 > 0**：到期 ⇒ **先 reject**（reason 列出全部 arms；让 `catch` 在泵里
//     drain 到、可以 log），随后泵记 timeout 并在 drain 之后 **fail Run**（与 `once` 的失败截止
//     同一条；用户 catch 了也照样 fail —— 除非它自己 `finish`）；
//   · 门 = **Run 侧入口**（`runSideAllowed`：Run 回调 / task continuation / 泵）；render 里 TypeError；
//   · 计入 `hasPendingWork`（等待期间 Run 保持存活）；Run 收口清账（`onRunClosed`）；
//   · `ctx.off` / owner release 撤掉臂 ⇒ 整组被外部清掉时 reject
//     （⛔ 不留下永不 settle 的 Promise —— 否则 Run 只能等 `--time-limit`）。
// ★ 实现 = 一组 `InstrHookKind::Once` 临时 hook（被动观察者、与 `once` 同一个 kind）+ 一条组账；
//   ⛔ 不用 `ctx.at` 多订阅：那需要 JS 侧 `off` 竞态（`waitFirst` 的老实现），且超时只能靠 guest 状态。
// =====================================================================================
JSValue jsCtxWaitAny(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.waitAny: 只用于 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "ctx.waitAny(arms, { timeoutMs })");
        if (!JS_IsArray(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: arms 必须是 AtWhere[]（至少 1 条）");
        }
        std::uint32_t arm_count = 0;
        {
            Value len_v = qjs::getProperty(ctx, argv[0], "length");
            if (len_v.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.waitAny: arms.length 读取失败");
            }
            if (!qjs::toUint32(ctx, len_v.raw(), &arm_count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.waitAny: arms.length 必须是数字");
            }
        }
        if (arm_count == 0) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: arms 至少 1 条（空数组 = 永远不会命中）");
        }
        // ★ 上限：每条臂 = 一条临时 hook（与 `ctx.at` 同一个 runtime 表）；给一个响亮的硬上限，
        //   ⛔ 不静默接受一个能在一拍里装几千条 hook 的调用。
        if (arm_count > 32) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: arms 最多 32 条（收到 %u）", arm_count);
        }
        if (!JS_IsObject(argv[1])) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: opts 必须是 { timeoutMs }（timeoutMs 必填且 > 0）");
        }
        std::string why;
        // ★ **先校验全部 where**：任何一条非法 ⇒ TypeError，且**一条 hook 都还没装**（不留半组）。
        std::vector<lift::InstrHookWhere> wheres;
        std::string arms_text;
        wheres.reserve(arm_count);
        for (std::uint32_t i = 0; i < arm_count; i += 1) {
            Value item = Value(ctx, JS_GetPropertyUint32(ctx, argv[0], i));
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.waitAny: arms[%u] 读取失败", i);
            }
            lift::InstrHookWhere where;
            if (!readAtWhere(ctx, item.raw(), &where, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.waitAny: arms[%u] %s", i, why.c_str());
            }
            if (!arms_text.empty()) arms_text += ", ";
            arms_text += describeAtWhere(where);
            wheres.push_back(where);
        }
        std::int64_t timeout = 0;
        if (!readPluginInt(ctx, argv[1], "timeoutMs", true, 0, &timeout, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: %s", why.c_str());
        }
        if (timeout <= 0) {
            return JS_ThrowTypeError(
                ctx, "ctx.waitAny: opts.timeoutMs 必填且 > 0（0 / 缺省 = 不允许永不结束的等待）");
        }
        const std::uint64_t now_ns = steadyNowNs();
        const std::uint64_t timeout_u = static_cast<std::uint64_t>(timeout);
        if (timeout_u > (std::numeric_limits<std::uint64_t>::max() - now_ns) / 1'000'000ull) {
            return JS_ThrowTypeError(ctx, "ctx.waitAny: opts.timeoutMs 过大（deadline 溢出）");
        }
        const std::uint64_t timeout_ns = timeout_u * 1'000'000ull;

        // ★ 与 `ctx.once` 同一条：**先建 Promise 再注册 hook**（失败路径一律返回 Promise）。
        JSValue funcs[2] = {JS_UNDEFINED, JS_UNDEFINED};
        Value promise(ctx, JS_NewPromiseCapability(ctx, funcs));
        if (promise.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.waitAny: Promise 创建失败");
        }
        Value resolve_fn(ctx, funcs[0]);
        Value reject_fn(ctx, funcs[1]);

        std::vector<std::uint32_t> handles;
        handles.reserve(arm_count);
        for (std::uint32_t i = 0; i < arm_count; i += 1) {
            const char* code = nullptr;
            const std::uint32_t handle =
                host->instrHookAddWhere(wheres[i], lift::InstrHookKind::Once, &code);
            if (handle == 0) {
                // ★ 半组装失败：把已经装上的臂逐条撤掉（⛔ 留下"没有账的幽灵 hook"）。
                for (const std::uint32_t h : handles) lift::instrHookRemove(h);
                rejectOnceValue(ctx, reject_fn.raw(),
                                std::string("ctx.waitAny: 第 ") + std::to_string(i) + " 条臂注册失败（" +
                                    (code != nullptr ? code : "unknown") + "）");
                return promise.take();
            }
            handles.push_back(handle);
        }
        const std::uint64_t serial = impl->next_wait_any_serial++;
        WaitAnyEntry entry;
        entry.handles = handles;
        entry.promise = promise.dup();
        entry.resolve = std::move(resolve_fn);
        entry.reject = std::move(reject_fn);
        entry.deadline_ns = now_ns + timeout_ns;
        entry.timeout_ms = static_cast<std::uint32_t>(timeout);
        entry.serial = serial;
        entry.arms_text = arms_text;
        try {
            impl->wait_anys.emplace(serial, std::move(entry));
            for (std::uint32_t i = 0; i < handles.size(); i += 1) {
                impl->wait_any_arms[handles[i]] = WaitAnyArmRef{serial, i};
            }
        } catch (...) {
            // 入账失败（分配失败）⇒ 撤掉全部臂 + 摘两半账，⛔ 不留幽灵。
            impl->wait_anys.erase(serial);
            for (const std::uint32_t h : handles) impl->wait_any_arms.erase(h);
            for (const std::uint32_t h : handles) lift::instrHookRemove(h);
            throw;
        }
        return promise.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.waitAny: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxAt(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        // ★ P0：门 = Run 侧入口（与 `once` / `task` / `delay` 同一条；H1/H2 已取消）。
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.at: 只用于 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "ctx.at(where, handler)");
        if (!JS_IsFunction(ctx, argv[1])) {
            return JS_ThrowTypeError(ctx, "ctx.at: handler 必须是函数（tick, next) => …）");
        }
        lift::InstrHookWhere where;
        std::string why;
        if (!readAtWhere(ctx, argv[0], &where, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.at: %s", why.c_str());
        }
        const char* code = nullptr;
        const std::uint32_t handle = host->instrHookAddWhere(where, lift::InstrHookKind::Sub, &code);
        if (handle == 0) {
            // 失败 ⇒ `undefined`（宿主已打一行 error / no_injection 的响亮 report）；⛔ 不编假 id。
            return JS_UNDEFINED;
        }
        AtSub sub;
        sub.handler = Value(ctx, JS_DupValue(ctx, argv[1]));
        sub.serial = impl->next_at_serial++;
        sub.where = describeAtWhere(where);
        sub.plugin = impl->active_plugin;
        // ★ per-plugin profile 的归因键：**登记时**的注册项下标（pump / task continuation 里
        //   `active_plugin` 为空 ⇒ `kNoPluginIndex` ⇒ 这个订阅的 tick 样本丢弃）。
        sub.profile_index = impl->active_plugin_index;
        try {
            impl->at_subs.emplace(handle, std::move(sub));
        } catch (...) {
            // 入账失败（分配失败）⇒ 不许留下"已装 Entry、没有 handler"的僵尸订阅。
            lift::instrHookRemove(handle);
            throw;
        }
        return qjs::newInt32(ctx, static_cast<std::int32_t>(handle)).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.at: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxOff(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        // ★ 门与写类 trampoline **故意不同**（F-2）：`off` 是**只减**操作（不写 guest、不让 Run 更长）
        //   ⇒ tick handler / 泵里的 continuation / render 里都该能撤。⛔ 不判 `inCallback()`。
        if (host == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.off: 不在插件上下文里（没有宿主来路）");
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "ctx.off(handle)");
        if (!JS_IsNumber(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.off: handle 必须是订阅 id（> 0）");
        }
        double d = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &d) || !std::isfinite(d) || d < 1.0 || d > 4294967295.0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.off: handle 必须是订阅 id（1..2^32-1）");
        }
        // 幂等：不存在 / 撤过 ⇒ false（⛔ 不抛）。
        return qjs::newBool(ctx, host->instrHookRemove(static_cast<std::uint32_t>(d))).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.off: 宿主异常（C++ exception at script boundary）");
    }
}

// `{localInt|globalInt|localPtrInt}` 三选一（`handle.patch` 与 `tick.patch` **同一份**解析）。
// ★ `localPtrInt` = patch `local-ptr n` **指向**的 dword（按 int 语义写：ENC），⛔ 不是指针槽本身；
//   `localInt` / `globalInt` 才是槽本身。
int readPatchTargetArg(JSContext* ctx, JSValueConst value, lift::InstrPatchKind* kind,
                       std::uint32_t* index, std::string* why) {
    std::int32_t local_ptr_int = -1;
    std::int32_t local_int = -1;
    std::int32_t global_int = -1;
    // ★ scriptlet：`{scriptArg:n}` = 第 n 个操作数（1..N）的裸 raw。POC 不把它放进 `plugin.d.ts`
    //   的 `InstrHookTarget`（JS 面的正式入口是 `tick.scriptlet`），但解析器支持它（内部 / 夹具）。
    std::int32_t script_arg = -1;
    if (!readInt32(ctx, value, "localPtrInt", false, -1, &local_ptr_int, why) ||
        !readInt32(ctx, value, "localInt", false, -1, &local_int, why) ||
        !readInt32(ctx, value, "globalInt", false, -1, &global_int, why) ||
        !readInt32(ctx, value, "scriptArg", false, -1, &script_arg, why)) {
        return -1;
    }
    int targets = 0;
    if (local_ptr_int >= 0) targets += 1;
    if (local_int >= 0) targets += 1;
    if (global_int >= 0) targets += 1;
    if (script_arg >= 0) targets += 1;
    if (targets == 1) {
        if (local_ptr_int >= 0) {
            *kind = lift::InstrPatchKind::LocalPtrInt;
            *index = static_cast<std::uint32_t>(local_ptr_int);
        } else if (local_int >= 0) {
            *kind = lift::InstrPatchKind::LocalInt;
            *index = static_cast<std::uint32_t>(local_int);
        } else if (global_int >= 0) {
            *kind = lift::InstrPatchKind::GlobalInt;
            *index = static_cast<std::uint32_t>(global_int);
        } else {
            *kind = lift::InstrPatchKind::ScriptArg;
            *index = static_cast<std::uint32_t>(script_arg);
        }
    }
    return targets;
}


// `tick.patch(target, value)`：one-shot 覆盖（只作用于本拍命中的条目；回执同其它写面）。
JSValue jsTickPatch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        TickRef* tick = impl != nullptr ? tickRefOf(ctx, this_val, impl) : nullptr;
        if (tick == nullptr) {
            return JS_ThrowPlainError(
                ctx, "tick.patch: 这个 Tick 已过期（stale_tick：Tick 只在产生它的那次入口内有效）");
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) return JS_ThrowTypeError(ctx, "tick.patch: 不在插件上下文里（没有宿主来路）");
        // ★ 归属：在 at handler 的同步调用期间 = **那条订阅**；链外（drain / once）回落到 Tick.id。
        const std::uint32_t handle = impl->tick_writer != 0 ? impl->tick_writer : tick->handle;
        if (argc < 1) return JS_ThrowTypeError(ctx, "tick.patch(target, value)");
        std::string why;
        lift::InstrPatchKind kind = lift::InstrPatchKind::LocalInt;
        std::uint32_t index = 0;
        const int targets = readPatchTargetArg(ctx, argv[0], &kind, &index, &why);
        if (targets < 0) return JS_ThrowTypeError(ctx, "tick.patch: %s", why.c_str());
        if (targets != 1) {
            return JS_ThrowTypeError(ctx, "tick.patch: 要给 localPtrInt / localInt / globalInt 之一");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "tick.patch(target, value)");
        double value_d = 0.0;
        if (!JS_IsNumber(argv[1]) || !qjs::toDouble(ctx, argv[1], &value_d) || !std::isfinite(value_d)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "tick.patch: value 必须是有限数字");
        }
        // ★ `once` 的 Tick **不允许** `tick.patch`（订阅在 resolve 时已经结算 ⇒ 覆盖无处落地）。
        if (tick->once) {
            Value out = makeReceiptObject(ctx, false, false, false, "once_tick", 0, 0);
            if (out.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "tick.patch: 回执对象写入失败");
            }
            return out.take();
        }
        const char* code = nullptr;
        const bool ok = host->instrHookSetTickPatch(
            handle, kind, index, static_cast<std::uint32_t>(static_cast<std::int32_t>(value_d)), &code);
        Value out = makeReceiptObject(ctx, ok, false, ok, code, 0, 0);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "tick.patch: 回执对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "tick.patch: 宿主异常（C++ exception at script boundary）");
    }
}

// `tick.scriptlet(ops)`（POC）：把一段**白名单指令流**写到 arena，入口 = 本拍命中的 `0x8C jmp`。
//   ops 元素 = `{op:"movGlobal", id, value}` / `{op:"movLocal", id, value}` /
//   `{op:"callScript", id}` / `{op:"callGuest", pos}`；最多 16 条（`kScriptletMaxOps`）。
//   ★ 结构错（不是数组 / 未知 op / 未知字段 / 非整数）⇒ **TypeError**（不产生回执）；
//     入口不是 `0x8C`（或操作数 type≠0 / 编码失败 / 目标越界 / 槽满）⇒ 回执 `{accepted:false,applied:false,code}`。
//   ★ `ctx.once` 的 Tick ⇒ 回执 `once_tick`（临时条目已结算，没有落地的地方）。
JSValue jsTickScriptlet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const char* api = "tick.scriptlet";
    try {
        Impl* impl = implOf(ctx);
        TickRef* tick = impl != nullptr ? tickRefOf(ctx, this_val, impl) : nullptr;
        if (tick == nullptr) {
            return JS_ThrowPlainError(
                ctx, "%s: 这个 Tick 已过期（stale_tick：Tick 只在产生它的那次入口内有效）", api);
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) return JS_ThrowTypeError(ctx, "%s: 不在插件上下文里（没有宿主来路）", api);
        if (tick->once) {
            Value out = makeReceiptObject(ctx, false, false, false, "once_tick", 0, 0);
            if (out.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
            }
            return out.take();
        }
        if (argc < 1 || !JS_IsArray(argv[0])) {
            return JS_ThrowTypeError(ctx, "%s(ops): ops 必须是数组（最多 %u 条）", api,
                                     lift::kScriptletMaxOps);
        }
        std::uint32_t count = 0;
        {
            Value len_v = qjs::getProperty(ctx, argv[0], "length");
            if (len_v.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: ops.length 读取失败", api);
            }
            if (!qjs::toUint32(ctx, len_v.raw(), &count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: ops.length 必须是数字", api);
            }
        }
        if (count > lift::kScriptletMaxOps) {
            return JS_ThrowTypeError(ctx, "%s: 最多 %u 条 op（收到 %u）", api,
                                     lift::kScriptletMaxOps, count);
        }
        std::vector<lift::ScriptletOp> ops;
        ops.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            Value item(ctx, JS_GetPropertyUint32(ctx, argv[0], i));
            if (item.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: ops[%u] 读取失败", api, i);
            }
            if (!item.isObject() || JS_IsArray(item.raw())) {
                return JS_ThrowTypeError(ctx, "%s: ops[%u] 必须是对象", api, i);
            }
            Value op_v = qjs::getProperty(ctx, item.raw(), "op");
            std::string op_name;
            if (op_v.isException() || !op_v.isString() ||
                !qjs::toString(ctx, op_v.raw(), &op_name)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(
                    ctx,
                    "%s: ops[%u].op 必须是 \"movGlobal\" / \"movLocal\" / \"callScript\" / \"callGuest\"",
                    api, i);
            }
            // ★ 严格字段集：`movGlobal` / `movLocal` 只认 op/id/value，`callScript` 只认 op/id，
            //   `callGuest` 只认 op/pos。（"其它字段"= 结构错 ⇒ TypeError；⛔ 不静默忽略，
            //   否则拼错的 id 会变成 0。）
            const char* fields_of =
                (op_name == "movGlobal" || op_name == "movLocal")
                    ? "op/id/value"
                    : (op_name == "callGuest" ? "op/pos" : "op/id");
            JSPropertyEnum* table = nullptr;
            std::uint32_t nfields = 0;
            if (JS_GetOwnPropertyNames(ctx, &table, &nfields, item.raw(),
                                       JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: ops[%u] 的属性读取失败", api, i);
            }
            std::string bad_field;
            for (std::uint32_t f = 0; f < nfields; ++f) {
                const char* raw_key = JS_AtomToCString(ctx, table[f].atom);
                if (raw_key == nullptr) {
                    qjs::clearException(ctx);
                    bad_field = "?";
                    break;
                }
                std::string key(raw_key);
                JS_FreeCString(ctx, raw_key);
                const bool allowed =
                    key == "op" || (key == "id" && op_name != "callGuest") ||
                    (key == "value" && (op_name == "movGlobal" || op_name == "movLocal")) ||
                    (key == "pos" && op_name == "callGuest");
                if (!allowed) {
                    bad_field = key;
                    break;
                }
            }
            JS_FreePropertyEnum(ctx, table, nfields);
            if (!bad_field.empty()) {
                return JS_ThrowTypeError(ctx, "%s: ops[%u] 不认识的字段 \"%s\"（%s 只认 %s）", api, i,
                                         bad_field.c_str(), op_name.c_str(), fields_of);
            }
            const auto read_u32 = [&](const char* name, std::uint32_t* out) {
                Value v = qjs::getProperty(ctx, item.raw(), name);
                if (v.isException()) {
                    qjs::clearException(ctx);
                    return false;
                }
                if (v.isUndefined() || !v.isNumber()) return false;
                double d = 0.0;
                if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
                    qjs::clearException(ctx);
                    return false;
                }
                // 与 `tick.local.*` 同一口径：0..2^32-1 的整数，⛔ 不截断小数。
                if (d < 0.0 || d > 4294967295.0 || d != std::floor(d)) return false;
                *out = static_cast<std::uint32_t>(d);
                return true;
            };
            lift::ScriptletOp parsed;
            if (op_name == "movGlobal" || op_name == "movLocal") {
                // `mov (global-int id) value` / `mov (local-int id) value` —— 两者同构（20 B），
                // 只有编码里的 operand 1 type 不同（3 = global-int / 9 = local-int）。`movLocal` 的
                // `id` 是**当前帧的 int local 槽号**（帧内上界由宿主 `instrHookScriptlet` 判 ⇒
                // 越界回执 `bad_target`）。
                parsed.kind = op_name == "movGlobal" ? lift::ScriptletOpKind::MovGlobal
                                                     : lift::ScriptletOpKind::MovLocal;
                if (!read_u32("id", &parsed.id) || !read_u32("value", &parsed.value)) {
                    return JS_ThrowTypeError(
                        ctx, "%s: ops[%u].id / .value 必须是 0..2^32-1 的整数", api, i);
                }
            } else if (op_name == "callScript") {
                parsed.kind = lift::ScriptletOpKind::CallScript;
                if (!read_u32("id", &parsed.id)) {
                    return JS_ThrowTypeError(ctx, "%s: ops[%u].id 必须是 0..2^32-1 的整数", api, i);
                }
            } else if (op_name == "callGuest") {
                // `call pos`：`pos` 与 `ctx.at` 的 `pos` 同坐标（0x3C + 字节偏移）。
                parsed.kind = lift::ScriptletOpKind::CallGuest;
                if (!read_u32("pos", &parsed.pos)) {
                    return JS_ThrowTypeError(ctx, "%s: ops[%u].pos 必须是 0..2^32-1 的整数", api, i);
                }
            } else {
                return JS_ThrowTypeError(
                    ctx,
                    "%s: ops[%u].op 只认 \"movGlobal\" / \"movLocal\" / \"callScript\" / \"callGuest\"",
                    api, i);
            }
            ops.push_back(parsed);
        }
        const std::uint32_t handle = impl->tick_writer != 0 ? impl->tick_writer : tick->handle;
        const char* code = nullptr;
        const bool ok = host->instrHookScriptlet(handle, ops, &code);
        Value out = makeReceiptObject(ctx, ok, false, ok, code, 0, 0);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）", api);
    }
}

// =====================================================================================
// `tick.scriptletImage(bytes, opts?)`：**构建期已编码**的指令流（不是运行期 ops 数组）。
//
//   bytes = number[]（每个 0..255；长度 4 的倍数、≤ `kScriptletImageMaxBytes`）—— **不含**尾条 jmp；
//   opts  = 可选 `{ paramOffset?, paramValue? }`：把**裸 u32**（⛔ 不 ENC）写进 bytes 内 4 字节
//           对齐的偏移（典型用途：`mov (global-int b222) <mapId>` 的立即数）。
//
// ★ 与 `tick.scriptlet(ops)` **共用** arena / active 栈 / 入口 one-shot patch / 恢复：宿主侧是
//   同一份安装尾段（`scriptletInstall`），这里只多出"拷贝已编码字节 + 可选 param"。
// ★ 结构错（bytes 不是数组 / 元素不是 0..255 整数 / opts 不是对象 / 未知字段）⇒ **TypeError**
//   （不产生回执）。
// ★ 长度 / param / 入口 / 槽位这类**宿主状态**问题 ⇒ 回执 `{accepted:false,applied:false,code}`：
//   `bad_entry` / `bad_bytes` / `bad_param`（含"只有 paramValue 没有 paramOffset"）/
//   `no_slot` / `bad_target` / `not_hit` / `once_tick`。
// =====================================================================================
// opts 的严格字段集：只认 `paramOffset` / `paramValue`（拼错的字段会让 param 静默不写 ⇒ TypeError）。
bool readScriptletImageParam(JSContext* ctx, JSValueConst opts, lift::ScriptletImageParam* out,
                             std::string* why) {
    JSPropertyEnum* table = nullptr;
    std::uint32_t nfields = 0;
    if (JS_GetOwnPropertyNames(ctx, &table, &nfields, opts,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        qjs::clearException(ctx);
        *why = "opts 的属性读取失败";
        return false;
    }
    std::string bad_field;
    for (std::uint32_t f = 0; f < nfields; ++f) {
        const char* raw_key = JS_AtomToCString(ctx, table[f].atom);
        if (raw_key == nullptr) {
            qjs::clearException(ctx);
            bad_field = "?";
            break;
        }
        std::string key(raw_key);
        JS_FreeCString(ctx, raw_key);
        if (key != "paramOffset" && key != "paramValue") {
            bad_field = key;
            break;
        }
    }
    JS_FreePropertyEnum(ctx, table, nfields);
    if (!bad_field.empty()) {
        *why = "不认识的字段 \"" + bad_field + "\"（opts 只认 paramOffset / paramValue）";
        return false;
    }
    const auto read_u32 = [&](const char* name, bool* present, std::uint32_t* value) {
        Value v = qjs::getProperty(ctx, opts, name);
        if (v.isException()) {
            qjs::clearException(ctx);
            return false;
        }
        if (v.isUndefined()) {
            *present = false;
            return true;
        }
        *present = true;
        if (!v.isNumber()) return false;
        double d = 0.0;
        if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
            qjs::clearException(ctx);
            return false;
        }
        // 与 `tick.local.*` / `scriptlet(ops)` 同一口径：0..2^32-1 的整数，⛔ 不截断小数。
        if (d < 0.0 || d > 4294967295.0 || d != std::floor(d)) return false;
        *value = static_cast<std::uint32_t>(d);
        return true;
    };
    out->present = false;
    out->malformed = false;
    out->offset = 0;
    out->value = 0;
    bool has_offset = false;
    bool has_value = false;
    if (!read_u32("paramOffset", &has_offset, &out->offset) ||
        !read_u32("paramValue", &has_value, &out->value)) {
        *why = "paramOffset / paramValue 必须是 0..2^32-1 的整数";
        return false;
    }
    out->present = has_offset;
    // ★ 给了值却没有偏移 = 请求自相矛盾（⛔ 不猜 0 偏移写坏镜像首 dword）⇒ 回执 `bad_param`。
    out->malformed = has_value && !has_offset;
    return true;
}

JSValue jsTickScriptletImage(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    const char* api = "tick.scriptletImage";
    try {
        Impl* impl = implOf(ctx);
        TickRef* tick = impl != nullptr ? tickRefOf(ctx, this_val, impl) : nullptr;
        if (tick == nullptr) {
            return JS_ThrowPlainError(
                ctx, "%s: 这个 Tick 已过期（stale_tick：Tick 只在产生它的那次入口内有效）", api);
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) return JS_ThrowTypeError(ctx, "%s: 不在插件上下文里（没有宿主来路）", api);
        if (tick->once) {
            Value out = makeReceiptObject(ctx, false, false, false, "once_tick", 0, 0);
            if (out.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
            }
            return out.take();
        }
        if (argc < 1 || !JS_IsArray(argv[0])) {
            return JS_ThrowTypeError(ctx, "%s(bytes, opts?)：bytes 必须是数组", api);
        }
        std::uint32_t count = 0;
        {
            Value len_v = qjs::getProperty(ctx, argv[0], "length");
            if (len_v.isException()) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: bytes.length 读取失败", api);
            }
            if (!qjs::toUint32(ctx, len_v.raw(), &count)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: bytes.length 必须是数字", api);
            }
        }
        // ★ 长度先判：只有"结构上可能合法"的长度才逐元素读。非法长度**仍把真实长度交给宿主**
        //   ⇒ 回执 `bad_bytes`（而不是在 JS 层吞成 TypeError），且 `not_hit` / `once_tick` 的
        //   词表顺序与宿主一致。
        const bool length_ok = (count & 3u) == 0 && count <= lift::kScriptletImageMaxBytes;
        std::vector<std::uint8_t> bytes;
        if (length_ok && count != 0) {
            bytes.resize(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                Value item(ctx, JS_GetPropertyUint32(ctx, argv[0], i));
                if (item.isException()) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(ctx, "%s: bytes[%u] 读取失败", api, i);
                }
                double d = 0.0;
                if (!item.isNumber() || !qjs::toDouble(ctx, item.raw(), &d) || !std::isfinite(d)) {
                    qjs::clearException(ctx);
                    return JS_ThrowTypeError(ctx, "%s: bytes[%u] 必须是 0..255 的整数", api, i);
                }
                if (d < 0.0 || d > 255.0 || d != std::floor(d)) {
                    return JS_ThrowTypeError(ctx, "%s: bytes[%u] 必须是 0..255 的整数", api, i);
                }
                bytes[i] = static_cast<std::uint8_t>(d);
            }
        }
        lift::ScriptletImageParam param;
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
            if (!JS_IsObject(argv[1]) || JS_IsArray(argv[1])) {
                return JS_ThrowTypeError(ctx, "%s: opts 必须是对象（{ paramOffset?, paramValue? }）",
                                         api);
            }
            std::string why;
            if (!readScriptletImageParam(ctx, argv[1], &param, &why)) {
                return JS_ThrowTypeError(ctx, "%s: %s", api, why.c_str());
            }
        }
        const std::uint32_t handle = impl->tick_writer != 0 ? impl->tick_writer : tick->handle;
        const char* code = nullptr;
        // ★ `bytes.data()`：`length_ok == false` 时是空 vector 的 data（宿主先判长度、**不碰指针**
        //   ⇒ 安全地拿到 `bad_bytes`）。
        const bool ok = host->instrHookScriptletImage(
            handle, bytes.data(), static_cast<std::size_t>(count), param, &code);
        Value out = makeReceiptObject(ctx, ok, false, ok, code, 0, 0);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）", api);
    }
}

// =====================================================================================
// S2c · `Tick`（v2 形状）
//
//   tick = {
//     id,                                 // hits[0].handle（链里第一条订阅；要自己的 id 就在 at 时存返回值）
//     now: { script, pos, opcode? },      // ★ 值快照（读不到 opcode ⇒ **缺键**，⛔ 不是 0）
//     local: { int(i), ptr(i), ptrDword(i) },  // ★ 活读 guest（语义值 = DEC；越界/没 key ⇒ undefined）
//     log(level, message, data?),         // 复用 jsCtxLog（一份实现、两条出口）
//     script, pos, opcode?                // ★ deprecated 平铺（S2a/S2b 的夹具与 d.ts 用着；S4 删）
//   }
// ★ 两个入口（`ctx.once` / `ctx.at`）**共用**这一个：两处 Tick 逐字段同形。
// ★ 有效期 = 产生它的那一次 tick 入口（**含该入口的 drain**）：`Impl::ticks` 在入口末尾 clear
//   ⇒ 之后任何 `local.*` 抛 `stale_tick`；`now` 是快照、`log` 是宿主出口 ⇒ 仍可用。
// =====================================================================================
constexpr const char* kTickProp = "__tick";

/** 从对象的隐藏键 `__tick`（serial）查 `Impl::ticks`；查不到 ⇒ nullptr（= **stale**）。 */
TickRef* tickRefOf(JSContext* ctx, JSValueConst obj, Impl* impl) {
    if (impl == nullptr) return nullptr;
    Value v = qjs::getProperty(ctx, obj, kTickProp);
    if (v.isException()) {
        qjs::clearException(ctx);
        return nullptr;
    }
    if (!v.isNumber()) return nullptr;
    double d = 0.0;
    if (!qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d) || d < 1.0) {
        qjs::clearException(ctx);
        return nullptr;
    }
    const auto it = impl->ticks.find(static_cast<std::uint32_t>(d));
    return it == impl->ticks.end() ? nullptr : &it->second;
}

/** `__tick = serial` 的隐藏键（与 `markConfigObject` 的 `__render` 同一先例：不可枚举、只读）。 */
bool markTickObject(JSContext* ctx, JSValueConst obj, std::uint32_t serial) {
    return JS_DefinePropertyValueStr(ctx, obj, kTickProp,
                                     JS_NewInt32(ctx, static_cast<std::int32_t>(serial)), 0) >= 0;
}

/** `tick.local.*` 的公共壳：几何校验 → 查 Tick（stale 抛）→ 宿主读 → `undefined` / int32。 */
JSValue tickLocalRead(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
                      lift::InstrLocalKind kind, const char* fn) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr) return JS_ThrowPlainError(ctx, "%s: 实例缺失（stale_tick）", fn);
        TickRef* tick = tickRefOf(ctx, this_val, impl);
        if (tick == nullptr) {
            // ★ 需求原文：捕获的旧 Tick 跨入口使用由 generation/epoch 抛 stale。
            return JS_ThrowPlainError(
                ctx, "%s: 这个 Tick 已过期（stale_tick：Tick 只在产生它的那次入口内有效）", fn);
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) {
            return JS_ThrowTypeError(ctx, "%s: 不在插件上下文里（没有宿主来路）", fn);
        }
        if (argc < 1 || !JS_IsNumber(argv[0])) {
            return JS_ThrowTypeError(ctx, "%s(index): index 必须是整数", fn);
        }
        double d = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &d) || !std::isfinite(d) || d < 0.0 || d > 4294967295.0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s(index): index 必须是 0..2^32-1 的整数", fn);
        }
        // ★ S2c-2 复审 F9：小数**不截断**（与 `readAtWhereU32` 同一口径；越界仍是 `undefined`，
        //   见下 —— 那是边界，不是类型错）。修前 `int(1.5)` 被 static_cast 成 1，读到相邻槽。
        if (d != std::floor(d)) {
            return JS_ThrowTypeError(ctx, "%s(index): index 必须是整数（⛔ 不截断小数）", fn);
        }
        std::uint32_t value = 0;
        if (!host->readLocal(tick->local, kind, static_cast<std::uint32_t>(d), &value)) {
            // 越界 / 未提交 / 指针 0 / 没有 key ⇒ **undefined**（⛔ 不编 0：0 是合法值）。
            return JS_UNDEFINED;
        }
        // 与本仓其余整数出口同一口径（`capture()` 的 `last_ints` / `last_ptr_targets` 也是 int32）。
        return qjs::newInt32(ctx, static_cast<std::int32_t>(value)).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）", fn);
    }
}

JSValue jsTickLocalInt(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return tickLocalRead(ctx, this_val, argc, argv, lift::InstrLocalKind::Int, "tick.local.int");
}

JSValue jsTickLocalPtr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return tickLocalRead(ctx, this_val, argc, argv, lift::InstrLocalKind::Ptr, "tick.local.ptr");
}

JSValue jsTickLocalPtrDword(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return tickLocalRead(ctx, this_val, argc, argv, lift::InstrLocalKind::PtrDword, "tick.local.ptrDword");
}

/** 组一个 Tick（值表 + JS 对象）；失败 ⇒ false（调用方一行 error，不 fail Run）。
 *  `once` = 这个 Tick 由 `runOnceResolve` 造（`ctx.once` 的 resolve 值）⇒ `tick.patch` 回执
 *  `once_tick`（S2c-2 复审 F2）。`ctx.at` 的 Tick 一律 `once=false`。 */
bool makeTickObject(Impl& impl, const lift::InstrHit& hit, bool once, Value* out) {
    JSContext* ctx = impl.ctx;
    // ★ 先把**值**拷进表（Tick 的唯一 owner）：⛔ 不存 `InstrHit*` / `hit.script` 指针 ——
    //   条目可能在本次入口内被摘（`off` / once resolve / handler 失败）⇒ 必悬垂。
    const std::uint32_t serial = impl.next_tick_serial++;
    TickRef ref;
    ref.handle = hit.handle;
    ref.script_id = hit.script_id;
    ref.pos = hit.pos;
    ref.opcode = hit.opcode;
    ref.opcode_ok = hit.opcode_ok;
    ref.script = hit.script != nullptr ? std::string(hit.script) : std::string();
    ref.local.int_base = hit.int_base;
    ref.local.int_count = hit.int_count;
    ref.local.ptr_base = hit.ptr_base;
    ref.local.ptr_count = hit.ptr_count;
    ref.local.codec_key = hit.codec_key;
    ref.local.has_key = hit.codec_ok;
    ref.once = once;
    try {
        impl.ticks[serial] = std::move(ref);
    } catch (...) {
        return false;
    }
    // ★ 之后一律读**表里那份**（`ref` 已经被 move 走 ⇒ 它的 `std::string script` 是空的）。
    const TickRef& tick = impl.ticks[serial];

    Value obj = qjs::newObject(ctx);
    if (obj.isException()) {
        qjs::clearException(ctx);
        impl.ticks.erase(serial);
        return false;
    }
    Value now = qjs::newObject(ctx);
    Value local = qjs::newObject(ctx);
    if (now.isException() || local.isException()) {
        qjs::clearException(ctx);
        impl.ticks.erase(serial);
        return false;
    }
    bool ok = markTickObject(ctx, obj.raw(), serial) && markTickObject(ctx, local.raw(), serial);
    // ---- now（值快照）----
    if (ok) ok = defineReadOnly(ctx, now.raw(), "script", qjs::newString(ctx, tick.script));
    if (ok) ok = defineReadOnly(ctx, now.raw(), "pos", qjs::newInt32(ctx, static_cast<std::int32_t>(tick.pos)));
    if (ok && tick.opcode_ok) {
        ok = defineReadOnly(ctx, now.raw(), "opcode",
                            qjs::newInt32(ctx, static_cast<std::int32_t>(tick.opcode)));
    }
    // ---- local（活读）：三个函数 + 同一个隐藏 serial ----
    if (ok) ok = setFunction(ctx, local.raw(), "int", jsTickLocalInt, 1, nullptr);
    if (ok) ok = setFunction(ctx, local.raw(), "ptr", jsTickLocalPtr, 1, nullptr);
    if (ok) ok = setFunction(ctx, local.raw(), "ptrDword", jsTickLocalPtrDword, 1, nullptr);
    // ---- S2c-2：写面（`edit` / `input` / `patch`）----
    //   `edit` / `input` 是 guest 写的**唯一**入口（RunCtx 没有）。★ 子对象也必须带 `__tick`：
    //   trampoline 的 `this_val` 是 `edit.global` / `edit.local` / `input` 本身（不是 tick 对象）。
    Value edit = makeEditApi(impl);
    Value input = makeInputApi(impl);
    if (ok && !edit.isException() && !input.isException()) {
        Value edit_global = qjs::getProperty(ctx, edit.raw(), "global");
        Value edit_local = qjs::getProperty(ctx, edit.raw(), "local");
        if (edit_global.isException() || !edit_global.isObject() || edit_local.isException() ||
            !edit_local.isObject()) {
            qjs::clearException(ctx);
            ok = false;
        } else {
            ok = markTickObject(ctx, edit.raw(), serial) && markTickObject(ctx, edit_global.raw(), serial) &&
                 markTickObject(ctx, edit_local.raw(), serial) && markTickObject(ctx, input.raw(), serial);
        }
    } else {
        if (edit.isException()) qjs::clearException(ctx);
        if (input.isException()) qjs::clearException(ctx);
        ok = false;
    }
    // ---- 成员表 ----
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "id", qjs::newInt32(ctx, static_cast<std::int32_t>(tick.handle)));
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "now", std::move(now));
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "local", std::move(local));
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "edit", std::move(edit));
    if (ok) ok = defineReadOnly(ctx, obj.raw(), "input", std::move(input));
    if (ok) ok = setFunction(ctx, obj.raw(), "patch", jsTickPatch, 2, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "scriptlet", jsTickScriptlet, 1, nullptr);
    if (ok) ok = setFunction(ctx, obj.raw(), "scriptletImage", jsTickScriptletImage, 2, nullptr);
    if (!ok) {
        qjs::clearException(ctx);
        impl.ticks.erase(serial);
        return false;
    }
    *out = std::move(obj);
    return true;
}

// =====================================================================================
// S2b · once 的结算 / task settle / 泵
// =====================================================================================

// 命中：组 Tick（与 `ctx.at` 同一个 `makeTickObject`）→ resolve → 撤临时 hook → 删账。
// ★ 顺序是**承重**的（S2 复审 S3）：`makeTickObject` 必须先把 `hit.script` 拷进 JS 字符串，
//   **再** `instrHookRemove` —— `InstrHit::script` 指回 hook 表里的条目，摘掉之后就是悬垂指针。
// ★ S2b-4（复审 S2-4）：`instrHookRemove` 会经 `on_released` 回到本实例；**先**把账摘掉再撤 hook，
//   这样 `on_released` 知道"这条是正常结算的"（否则它会把 resolve 当成被 `hook.clear()` 撤掉而 reject）。
//   ⛔ 不许在 `instrHookRemove` 之后再碰 `entry`（迭代器已失效）。
void runOnceResolve(Impl& impl, std::uint32_t handle, const lift::InstrHit& hit) {
    const auto entry = impl.onces.find(handle);
    if (entry == impl.onces.end()) return;
    Value tick;
    if (!makeTickObject(impl, hit, /*once=*/true, &tick)) {
        // 组 Tick 失败（宿主分配失败）⇒ 与"注册失败"同一口径：reject + 撤 hook（⛔ 不 fail Run）。
        rejectOnceValue(impl.ctx, entry->second.reject.raw(), "ctx.once: 组 Tick 失败");
        impl.onces.erase(entry);
        lift::instrHookRemove(handle);
        return;
    }
    JSValueConst args[1] = {tick.raw()};
    Value ignored(impl.ctx, JS_Call(impl.ctx, entry->second.resolve.raw(), JS_UNDEFINED, 1, args));
    if (ignored.isException()) qjs::clearException(impl.ctx);
    // ★ S2b-4：resolve 之后再**先摘账、再撤 hook** ⇒ `on_released` 不会把这次正常结算当成
    //   "被 `hook.clear()` 撤掉"而再 reject 一次（`entry` 在 erase 之后失效，⛔ 不许再碰）。
    impl.onces.erase(entry);
    lift::instrHookRemove(handle);
}

// 超时：reject（原因点名 script/pos/timeoutMs）→ 撤 hook → 删账。**不在这里 fail Run** ——
// 父级裁决要求"先 drain 让 `catch` 有机会 log，再 fail"；fail 统一由 `pumpImpl` 在 drain 之后做。
bool runOnceTimeout(Impl& impl, std::uint32_t handle, std::string* reason_out) {
    const auto entry = impl.onces.find(handle);
    if (entry == impl.onces.end()) return false;
    // ★ P0：reason 用与 `ctx.at` 同一份 where 描述（五种形态都可能：`{script}` / `{opcode}` …）。
    const std::string reason = "once timeout (#" + std::to_string(entry->second.serial) + "): " +
                               describeAtWhere(entry->second.where) + "（timeoutMs=" +
                               std::to_string(entry->second.timeout_ms) + "）";
    rejectOnceValue(impl.ctx, entry->second.reject.raw(), reason);
    // ★ S2b-4：先摘账再撤 hook（理由同 `runOnceResolve`）⇒ `on_released` 不会把这次 timeout 再 reject 一次。
    impl.onces.erase(entry);
    lift::instrHookRemove(handle);
    if (reason_out != nullptr && reason_out->empty()) *reason_out = reason;
    return true;
}

// 到期：**先摘账、再 resolve**（`Promise<void>`）—— continuation 里可能再注册一个 delay，
// 所以不能一边迭代一边改表。★ 不 fail Run（delay 不是 trigger）。
void runDelayDue(Impl& impl, std::uint32_t serial) {
    const auto it = impl.delays.find(serial);
    if (it == impl.delays.end()) return;
    Value resolve = std::move(it->second.resolve);
    impl.delays.erase(it);
    JSValueConst args[1] = {JS_UNDEFINED};
    Value ignored(impl.ctx, JS_Call(impl.ctx, resolve.raw(), JS_UNDEFINED, 1, args));
    if (ignored.isException()) qjs::clearException(impl.ctx);
}

// =====================================================================================
// P1-fix S2 · `ctx.waitAny` 的命中 / 超时结算
// =====================================================================================

/**
 * 摘掉一组的**两半账**（`wait_anys` + `wait_any_arms`）并返回它的 handles。
 *
 * ★ 顺序 = 承重（与 `runOnceResolve` 同一条）：**先摘账、再撤 hook** ⇒ 逐条 `instrHookRemove` 触发的
 *   `on_released` 找不到这张 handle（⇒ 不会把一次正常结算当成"整组被 `hook.clear()` 撤掉"而再 reject）。
 * ⛔ 返回的 handles 由调用方撤（本函数不 `instrHookRemove`：超时路径要先 reject 再撤）。
 */
std::vector<std::uint32_t> takeWaitAnyHandles(Impl& impl, std::uint64_t serial) {
    std::vector<std::uint32_t> handles;
    const auto it = impl.wait_anys.find(serial);
    if (it == impl.wait_anys.end()) return handles;
    handles = it->second.handles;
    for (const std::uint32_t h : handles) impl.wait_any_arms.erase(h);
    impl.wait_anys.erase(it);
    return handles;
}

// 命中：组 `{ index, tick }` → resolve → 摘两半账 → 撤**整组** hook（含赢家自己）。
// ★ `makeTickObject` 必须先把 `hit.script` 拷进 JS 字符串（同 `runOnceResolve`）。
void runWaitAnyResolve(Impl& impl, std::uint64_t serial, std::uint32_t index,
                       const lift::InstrHit& hit) {
    const auto group = impl.wait_anys.find(serial);
    if (group == impl.wait_anys.end()) return;
    Value tick;
    if (!makeTickObject(impl, hit, /*once=*/true, &tick)) {
        // 组 Tick 失败（宿主分配失败）⇒ 与"注册失败"同一口径：reject + 撤整组（⛔ 不 fail Run）。
        rejectOnceValue(impl.ctx, group->second.reject.raw(), "ctx.waitAny: 组 Tick 失败");
        const std::vector<std::uint32_t> handles = takeWaitAnyHandles(impl, serial);
        for (const std::uint32_t h : handles) lift::instrHookRemove(h);
        return;
    }
    // ★ 返回 `{ index, tick }`（`index` 是**注册序**的臂下标；`tick` 与 `ctx.once` 的 Tick 同形）。
    Value result = qjs::newObject(impl.ctx);
    bool built = !result.isException();
    if (built) {
        built = defineReadOnly(impl.ctx, result.raw(), "index",
                               qjs::newInt32(impl.ctx, static_cast<std::int32_t>(index))) &&
                defineReadOnly(impl.ctx, result.raw(), "tick", std::move(tick));
    }
    if (!built) {
        qjs::clearException(impl.ctx);
        rejectOnceValue(impl.ctx, group->second.reject.raw(), "ctx.waitAny: 结果对象创建失败");
        const std::vector<std::uint32_t> handles = takeWaitAnyHandles(impl, serial);
        for (const std::uint32_t h : handles) lift::instrHookRemove(h);
        return;
    }
    // `group` 在 resolve 之后仍有效（erase 在下一行）；resolve 只排队微任务，不在本次 JS_Call 里跑
    // continuation ⇒ 可以在它之后马上撤 hook。
    JSValueConst args[1] = {result.raw()};
    Value ignored(impl.ctx, JS_Call(impl.ctx, group->second.resolve.raw(), JS_UNDEFINED, 1, args));
    if (ignored.isException()) qjs::clearException(impl.ctx);
    const std::vector<std::uint32_t> handles = takeWaitAnyHandles(impl, serial);
    for (const std::uint32_t h : handles) lift::instrHookRemove(h);
}

// 超时：reject（reason 列出全部 arms + timeoutMs）→ 摘两半账 → 撤整组。**不在这里 fail Run** ——
// 与 `runOnceTimeout` 同一条：先 drain 让 `catch` 有机会 log，fail 统一由 `pumpImpl` 在 drain 之后做。
bool runWaitAnyTimeout(Impl& impl, std::uint64_t serial, std::string* reason_out) {
    const auto it = impl.wait_anys.find(serial);
    if (it == impl.wait_anys.end()) return false;
    const std::string reason = "wait-any timeout (#" + std::to_string(it->second.serial) + "): [" +
                               it->second.arms_text + "]（timeoutMs=" +
                               std::to_string(it->second.timeout_ms) + "）";
    rejectOnceValue(impl.ctx, it->second.reject.raw(), reason);
    const std::vector<std::uint32_t> handles = takeWaitAnyHandles(impl, serial);
    for (const std::uint32_t h : handles) lift::instrHookRemove(h);
    if (reason_out != nullptr && reason_out->empty()) *reason_out = reason;
    return true;
}

// 每个入口末尾（drain 之后）检查 task：FULFILLED ⇒ 移除；REJECTED ⇒ **log + 忽略**；PENDING ⇒ 保留。
// ★ 用户口径（2026-11-28）：运行期回调（task / at / once / render）抛到最外层 = log + 忽略，
//   **不杀宿主 / 其他插件**。显式 `ctx.fail` / timeout 仍按合同（`pumpImpl` 的 fail）。
void settleTasks(Impl& impl, lift::ui::PluginCallHost* host) {
    if (impl.tasks.empty()) return;
    JSContext* ctx = impl.ctx;
    std::size_t keep = 0;
    for (std::size_t i = 0; i < impl.tasks.size(); ++i) {
        const JSPromiseStateEnum state = JS_PromiseState(ctx, impl.tasks[i].raw());
        if (state == JS_PROMISE_FULFILLED) continue;  // 移除
        if (state == JS_PROMISE_REJECTED) {
            // ★ Run 已收口（finish / quit / fail）后 task 的 reject = 取消的副作用 ⇒ **静默丢弃**
            //   （不 log、不覆盖读数）；只有还在跑的 Run 才按"回调异常 log + 忽略"。
            if (host != nullptr && !host->runTerminal()) {
                Value reason(ctx, JS_PromiseResult(ctx, impl.tasks[i].raw()));
                std::string text;
                formatThrownValue(ctx, impl.origin, reason.raw(), &text);
                if (text.empty()) text = impl.origin + ": ctx.task rejected";
                impl.active_plugin.empty() ? host->log("error", "ctx.task 失败（已忽略）：" + text)
                                           : host->log("error", "plugin '" + impl.active_plugin +
                                                                    "' 的 ctx.task 失败（已忽略）：" + text);
            }
            continue;  // 移除（失败任务不重复报）
        }
        // PENDING（登记时已校验是 Promise，⛔ 不会走到 NOT_A_PROMISE）⇒ 保留。
        if (keep != i) impl.tasks[keep] = std::move(impl.tasks[i]);
        ++keep;
    }
    impl.tasks.resize(keep);
}

/**
 * S2b · 非 tick 入口的 async 泵（**唯一实现**；调用点 = `PluginHost::onReadPoint` 与
 * `renderFrame()` 开头）。
 *
 * 语义 = 在**非 tick 入口**推进所有到期 / 可推进的异步状态：
 *   ① `Impl::delays` 的 deadline 到期 ⇒ **resolve**（`Promise<void>`；不 fail Run）；
 *   ①b `Impl::onces` 的 deadline 到期 ⇒ reject（先不 fail）；
 *   ② 用**同一 CPU 预算窗** drain 到静止（与 S2a 的入口 drain 同形）；
 *   ③ drain 之后检查 task settle；
 *   ④ 若刚才有 timeout ⇒ **现在** fail Run（`catch` 已经有机会 log；用户 catch 了也照样 fail）。
 *
 * ★ P0：泵是 **Run 侧入口**（`RunEntryScope`）⇒ 里面的 continuation 可以 `once` / `at` / `task` /
 *   `finish` / `fail` / `quit` / `profile` / `config*` / `appdata.stat` / `delay`。guest 写仍只能走
 *   `Tick`（`tick.edit/input/patch`）—— 泵里没有当前 Tick。`in_callback_` 仍 false
 *   （那一位在 `PluginHost` 手里，本函数够不到）。
 * ★ **预算保存-恢复**：render 边界调用时 `deadline_ns` 是 present_sdl 给本帧的墙钟预算，
 *   ⛔ 不能被泵清掉；泵自己只用 CPU 窗（与 S2a 的入口一致）。`overran` 取**或**：泵自己超预算要
 *   留下读数（guard `plugin/pump-budget`），但不能把外层入口的标记冲掉。
 */
void pumpImpl(Impl& impl, lift::ui::PluginCallHost* host, const lift::plugin::Budget& budget) {
    if (impl.ctx == nullptr) return;
    // ★ P0：Run 已到终态 ⇒ 不再推进任何异步状态（`delay` 的 resolve 也不调）：清表 + 早退。
    // ★ P1-fix S2：Run 已到终态 ⇒ `waitAny` 的组账也一并丢（⛔ 不留 pending / 不再跑 JS）。
    if (host != nullptr && host->runTerminal()) {
        impl.clearDelays();
        impl.clearWaitAnys();
        return;
    }
    // ★ P0：泵是 **Run 侧入口** ⇒ 里面的 continuation 可以注册 once/at/task、可以 finish/fail/quit、
    //   可以读 config / appdata / profile（H1/H2 已取消）；render 里的泵同样打开（render 自己的
    //   `RunEntryScope(..., false)` 在泵返回之后才重新生效 —— 嵌套的保存-恢复）。
    RunEntryScope run_entry(&impl, true);
    // ①a `ctx.delay` 到期 ⇒ resolve（**不 fail Run**）。与 once 的 timeout 分开：那个是失败截止。
    std::vector<std::uint32_t> due_delays;
    const std::uint64_t now_ns = steadyNowNs();
    for (const auto& kv : impl.delays) {
        if (now_ns >= kv.second.deadline_ns) due_delays.push_back(kv.first);
    }
    for (const std::uint32_t serial : due_delays) {
        runDelayDue(impl, serial);
    }
    // ① 到期检查（**墙钟**；与 2 ms 的 CPU 窗不同源，见 `OnceEntry`）。
    std::vector<std::uint32_t> expired;
    for (const auto& kv : impl.onces) {
        if (now_ns >= kv.second.deadline_ns) expired.push_back(kv.first);
    }
    std::string timeout_reason;
    for (const std::uint32_t handle : expired) {
        runOnceTimeout(impl, handle, &timeout_reason);
    }
    // ①b `ctx.waitAny` 的组 deadline（同一把墙钟；与 once 同一条"先 reject、drain 之后 fail"）。
    std::vector<std::uint64_t> expired_any;
    for (const auto& kv : impl.wait_anys) {
        if (now_ns >= kv.second.deadline_ns) expired_any.push_back(kv.first);
    }
    std::string wait_any_reason;
    for (const std::uint64_t serial : expired_any) {
        runWaitAnyTimeout(impl, serial, &wait_any_reason);
    }

    // ② 同一 CPU 预算窗 drain（先保存外层的 7 个字段）。
    const std::uint64_t prev_deadline_ns = impl.deadline_ns;
    const std::uint64_t prev_cpu_deadline_ns = impl.cpu_deadline_ns;
    const std::uint32_t prev_op_limit = impl.op_limit;
    const std::uint64_t prev_ops = impl.ops;
    const bool prev_overran = impl.overran;
    const std::uint64_t prev_paused_ns = impl.paused_ns;
    lift::ui::PluginCallHost* prev_host = impl.call_host;
    (void)lift::plugin::pluginThreadCpuNs();  // 预热（Windows 首次标定 ~0.8 ms；⛔ 不进窗）
    impl.deadline_ns = 0;
    impl.cpu_deadline_ns = 0;
    impl.op_limit = budget.op_limit;
    impl.ops = 0;
    impl.overran = false;
    impl.paused_ns = 0;
    impl.call_host = host;
    const std::uint64_t start_cpu_ns = lift::plugin::pluginThreadCpuNs();
    if (budget.deadline_ns != 0) impl.cpu_deadline_ns = start_cpu_ns + budget.deadline_ns;

    std::string drain_err;
    const bool drained = drainPendingJobs(impl, &drain_err);
    const bool pump_overran = impl.overran;
    // ③ task settle（drain 之后；与每个入口的检查同一条）。
    settleTasks(impl, host);
    // ④ 预算打断 = Run fail（泵里的忙等不能把 guest 卡死）。其它 drain 失败只记一行
    //    （带 `pump #N` 的唯一性 —— `PluginHost::log` 会对连续相同消息去重）。
    if (!drained) {
        if (pump_overran) {
            if (host != nullptr && !host->runTerminal()) {
                const std::string reason =
                    (drain_err.empty() ? std::string(impl.origin + ": interrupted") : drain_err) +
                    "\n(plugin: 泵里的异步状态超出预算（deadline / op_limit）⇒ 已中断)";
                host->fail("pump-budget", reason);
            }
        } else {
            const std::string text =
                "泵里的微任务失败（pump #" + std::to_string(++impl.pump_serial) + "）：" +
                (drain_err.empty() ? std::string("unknown") : drain_err);
            if (host != nullptr) {
                host->log("error", text);
            } else if (impl.call_host_persistent != nullptr) {
                impl.call_host_persistent->log("error", text);
            }
        }
    }
    // ⑤ timeout 是**失败截止**：drain 已让 catch 有机会 log，现在才 fail（用户 catch 了也照样 fail）。
    if (!timeout_reason.empty() && host != nullptr && !host->runTerminal()) {
        host->fail("once-timeout", timeout_reason);
    }
    // ⑤b `ctx.waitAny` 的超时同一条：`catch` 里 `finish(5)` 了 ⇒ runTerminal 已真 ⇒ 不覆盖读数。
    if (!wait_any_reason.empty() && host != nullptr && !host->runTerminal()) {
        host->fail("wait-any-timeout", wait_any_reason);
    }
    // 恢复外层字段（`overran` = 外层 or 泵自己的；别把泵的超预算读数冲掉）。
    impl.deadline_ns = prev_deadline_ns;
    impl.cpu_deadline_ns = prev_cpu_deadline_ns;
    impl.op_limit = prev_op_limit;
    impl.ops = prev_ops;
    impl.overran = prev_overran || pump_overran;
    impl.paused_ns = prev_paused_ns;
    impl.call_host = prev_host;
}

// =====================================================================================
// S2c · 链（`ctx.at`）：一次派发 = 一个 host→JS 入口 = 一条链
//
// 与 `call()` 的对齐（施工图 §D 的表）：
//   · race 写面：RunCtx 没有 `edit/input`；tick handler 里写只能走 `Tick`（`tick.edit/input/patch`）；
//   · ★ P0：tick 入口是 **Run 侧入口**（`Impl::in_run_entry = true`）⇒ 存下来的 RunCtx 上的
//     `once` / `at` / `task` / `finish` / `fail` / `quit` / `profile` / `config*` / `appdata.stat`
//     **允许**（父级裁决：tick handler 没有 RunCtx 参数，但"存到模块变量再用"按 Run 侧处理）；
//   · `call_host` = `call_host_persistent`（同 render；`tick.log` / 只读来路）；
//   · 预算 = `Budget{}` 生产缺省（sink 拿不到 runner 的预算；tick 是观察者）；
//   · 失败 = **摘 handler / 撤订阅 + 一行 log**，**不 fail Run**（观察者挂了让 guest 继续跑）。
// ★ 预算窗与 drain：`cpu_deadline_ns` 从 `JS_Call` 返回后**仍 armed**，drain 之后才清 ⇒
//   微任务里的忙等一样被中断（方案 A）。`deadline_ns` 也必须清（R3：上一帧 render 的墙钟
//   deadline 早已过期，不清就会在第一次中断误判）。
// ★ 链的顺序 = 注册序（`InstrHit` 数组的顺序 = entries 顺序 = handle 升序，runtime 保证）。
//   `once` 是**被动**观察者：截断**不**影响它（B-1）。
// =====================================================================================

/** `next()`：只在一个 at handler 的**同步** `JS_Call` 期间有效（`chain_step.active`）。 */
JSValue jsTickNext(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    Impl* impl = implOf(ctx);
    if (impl == nullptr || !impl->chain_step.active) {
        // ★ B-3：链外调用（存起来在 onTrigger / await 之后调）是"我以为我继续了、其实没有"的
        //   静默类错误 ⇒ 抛；continuation 里抛的会被 drain 取走（响亮）。
        return JS_ThrowTypeError(
            ctx, "next(): 只能在 ctx.at 的 handler **同步**执行期间调用（next_outside_chain）");
    }
    // ★ B-2：二次调用 = 幂等 no-op（语义上是同一个 bool，第二次不可能改变结果）。
    impl->chain_step.continued = true;
    return JS_UNDEFINED;
}

/**
 * S2c 的 host→JS 入口：**一次指令点派发**（probe 的一次 `on_hits`，`hits[0..n)` 按注册序）。
 *
 * ① 组一个 Tick（一次派发一个，全链共享同一个快照；缺它 ⇒ 一行 error、本拍不跑 handler）；
 * ② 同一预算窗里按注册序跑链：`at` 参与者受截断影响，`once` **不受**；
 * ③ 同一预算窗 drain 到静止（`plugin/drain-per-entry` 的 tick 方向）+ settleTasks；
 * ④ 恢复 7 个预算字段 + `ticks` / `chain_step`（嵌套派发）；**末尾 `ticks.clear()`** —— Tick 的
 *   有效期到此结束（之后 `local.*` = stale），再把外层入口的表搬回来（正常档 = 空）。
 */
void runInstrHits(Impl& impl, const lift::InstrHit* hits, std::size_t n) {
    if (impl.ctx == nullptr || hits == nullptr || n == 0) return;
    // ★ P0：tick handler 是 **Run 侧入口**（脚本把 RunCtx 存到模块变量后在 tick 里用它 = 允许；
    //   `once` / `at` / `task` / `finish` / … 都可调）。写面只有 `Tick`（`tick.edit/input/patch`）。
    RunEntryScope run_entry(&impl, true);
    // ★ F3（v2 延伸）：本入口（含 tick handler 与 drain 里的 continuation）fail / quit / exit ⇒
    //   已提交的 input 必须被立刻丢掉（`ctx.finish` 不丢 —— 那是正常收口）。
    struct AbortInputScope {
        lift::ui::PluginCallHost* host = nullptr;
        ~AbortInputScope() {
            if (host != nullptr && (host->failed() || host->quitRequested() || host->exitRequested())) {
                host->releaseAbortedInput();
            }
        }
    } abort_input{impl.call_host_persistent};
    // ⓪ 这次派发里有没有**本实例**的订阅 / handler？没有 ⇒ 零成本早退
    //   （hook 表是进程级的：另一个存活的 Impl 的 sink 也会收到同一次 on_hits）。
    //   ★ S2c-2 复审 F2：顺带记下**第一条属于本实例的 hit** —— Tick / 入口 error 行必须用它，
    //     ⛔ 不是 `hits[0]`（多 Impl 同活时 `hits[0]` 可能是别人的句柄 ⇒ `Tick.id` 张冠李戴）。
    bool any = false;
    bool need_tick = false;
    std::size_t owner_first = n;  // `n` = 没找到（= 早退）
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t handle = hits[i].handle;
        const bool is_once = impl.onces.find(handle) != impl.onces.end();
        const bool is_wait_any = !is_once && impl.wait_any_arms.find(handle) != impl.wait_any_arms.end();
        const bool is_sub = !is_once && !is_wait_any && impl.at_subs.find(handle) != impl.at_subs.end();
        if (!is_once && !is_wait_any && !is_sub) {
            continue;  // 别的 Impl 的句柄：⛔ 不参与本实例的任何判定
        }
        if (owner_first == n) owner_first = i;
        any = true;
        // `once` / `waitAny` 的 Tick 由各自的 resolve 造（不是链共享的那一个）。
        if (!is_once && !is_wait_any) need_tick = true;
    }
    if (!any || owner_first == n) return;

    // ★ S2c-1 复审 F3（S3）：`ticks` / `chain_step` 与预算字段**同一套保存-恢复**（嵌套派发；
    //   今天不可达、S2c-2 可达）。必须在 `makeTickObject` **之前**快照：本入口自己建的 Tick
    //   不能进"外层那份"，否则入口末尾的 `ticks.clear()` 会被这次快照悄悄抵消（stale 失效）。
    //   为什么必须保存（而不是只写注释）：一次嵌套派发（外层 tick handler 里经宿主能力触发
    //   probe）会在本函数入口把 `chain_step` 归零、末尾把 `ticks` 清空 ⇒ 外层 handler 剩余的
    //   `next()` 变 `next_outside_chain`、`local.*` 变 `stale_tick`，而且**没有任何症状**（外层
    //   已经认为这一拍是有效的）。⛔ 不保存 `next_tick_serial`：它只增不减 ⇒ 内层 serial 不与
    //   外层撞。
    std::map<std::uint32_t, TickRef> prev_ticks = impl.ticks;  // 值拷贝（正常档 = 空表，代价 0）
    const Impl::ChainStep prev_chain_step = impl.chain_step;
    const std::uint32_t prev_tick_writer = impl.tick_writer;
    impl.tick_writer = 0;

    // ① Tick：跑 handler **之前**组好（handler 可能 `off` 掉自己 / 摘条目 ⇒ Tick 必须是值拷贝）。
    //   `once` 的 Tick 由 `runOnceResolve` 用同一个 `makeTickObject` 造（id = 它自己的 handle）。
    //   ★ F2：一律取**本实例的第一条命中**（`owner_first`）—— `hits[0]` 可能是别的 Impl 的句柄。
    Value tick;
    if (need_tick) {
        if (!makeTickObject(impl, hits[owner_first], /*once=*/false, &tick)) {
            if (impl.call_host_persistent != nullptr) {
                impl.call_host_persistent->log("error", "ctx.at: 组 Tick 失败（本拍不跑 handler）");
            }
            return;
        }
    }

    const lift::plugin::Budget budget{};      // 2 ms CPU / 100k ops（`runtime/budget.h` 唯一真源）
    (void)lift::plugin::pluginThreadCpuNs();  // 预热（Windows 首次标定 ~0.8 ms；⛔ 不进窗）
    // ★ S2a 复审（S3）：tick 入口**保存-恢复**这 7 个预算字段（与 `call()` 的"入口独立"语义一致）。
    //   一旦 S2c 让 tick 能提输入 / 跑 guest，或某个宿主能力在 `call()` 里触发 probe，外层 2 ms 窗
    //   就会被 tick 的 `Budget{}` 悄悄换掉，而且**没有任何症状**。保存-恢复把这条前提变成结构保证。
    const std::uint64_t prev_deadline_ns = impl.deadline_ns;
    const std::uint64_t prev_cpu_deadline_ns = impl.cpu_deadline_ns;
    const std::uint32_t prev_op_limit = impl.op_limit;
    const std::uint64_t prev_ops = impl.ops;
    const bool prev_overran = impl.overran;
    const std::uint64_t prev_paused_ns = impl.paused_ns;
    impl.deadline_ns = 0;                     // ★ R3：上一帧 render 的墙钟 deadline 必须清
    impl.cpu_deadline_ns = 0;
    impl.op_limit = budget.op_limit;
    impl.ops = 0;
    impl.overran = false;
    impl.paused_ns = 0;

    lift::ui::PluginCallHost* prev = impl.call_host;
    impl.call_host = impl.call_host_persistent;  // `tick.log` / 只读来路；`inCallback()` 仍为 false
    impl.chain_step = Impl::ChainStep{};

    bool ok = true;
    bool js_called = false;
    std::string local_err;
    bool truncated = false;  // 只截断 **at 链参与者**（B-1）
    try {
        // `next()`：一个函数对象全链共用（"继续"位在 `chain_step`）。
        Value next_fn(impl.ctx, JS_NewCFunction(impl.ctx, jsTickNext, "next", 0));
        if (next_fn.isException()) {
            qjs::clearException(impl.ctx);
            ok = false;
            local_err = impl.origin + ": 组 next() 失败";
        } else {
            const std::uint64_t start_cpu = lift::plugin::pluginThreadCpuNs();
            impl.cpu_deadline_ns = budget.deadline_ns != 0 ? start_cpu + budget.deadline_ns : 0;
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t handle = hits[i].handle;
                // ---- 被动观察者：once（命中即 resolve；截断不影响）----
                if (impl.onces.find(handle) != impl.onces.end()) {
                    runOnceResolve(impl, handle, hits[i]);
                    js_called = true;
                    continue;
                }
                // ---- 被动观察者：`ctx.waitAny` 的一条臂（第一条命中胜出；截断不影响）----
                //   ★ 命中 ⇒ resolve `{index, tick}` + 撤**整组** hook。`hits` 已物化成值 ⇒ 同一次派发里
                //     后面的臂即使也在数组里，查到 `wait_any_arms` 已被摘掉就跳过（不会二次 resolve）。
                const auto any_arm = impl.wait_any_arms.find(handle);
                if (any_arm != impl.wait_any_arms.end()) {
                    const WaitAnyArmRef ref = any_arm->second;
                    runWaitAnyResolve(impl, ref.serial, ref.index, hits[i]);
                    js_called = true;
                    continue;
                }
                // ---- v2 `ctx.at` 的链参与者：受截断影响 ----
                const auto sub = impl.at_subs.find(handle);
                if (sub != impl.at_subs.end()) {
                    if (truncated) continue;
                    // ★ 擦除之后不许再碰 `sub`（`off` / 失败都会 erase）⇒ 先取走日志要用的两位。
                    const std::uint64_t sub_serial = sub->second.serial;
                    const std::string sub_plugin = sub->second.plugin;
                    // ★ per-plugin profile：归因键 = **登记时**记下的下标（⛔ 不按名字反查 —— 同名 /
                    //   嵌套都会串）；窗口 = 只有 `JS_Call` 本体（本入口末尾的共享 drain **不**归因）。
                    const std::size_t sub_profile_index = sub->second.profile_index;
                    Value fn(impl.ctx, JS_DupValue(impl.ctx, sub->second.handler.raw()));
                    impl.chain_step = Impl::ChainStep{true, false};
                    impl.tick_writer = handle;  // `tick.patch` 归到**这条订阅**
                    JSValueConst argv[2] = {tick.raw(), next_fn.raw()};
                    js_called = true;
                    const std::string saved_active = impl.active_plugin;
                    impl.active_plugin = sub_plugin;
                    const std::size_t saved_active_index = impl.active_plugin_index;
                    impl.active_plugin_index = sub_profile_index;
                    const std::uint64_t profile_gen = impl.profile_generation;
                    const std::uint64_t profile_start_ns =
                        impl.profile_on ? lift::plugin::pluginNowNs() : 0;
                    Value ret(impl.ctx, JS_Call(impl.ctx, fn.raw(), JS_UNDEFINED, 2, argv));
                    // ★ 关窗在 `JS_Call` 返回**立刻**（drain 与它后面的日志都不在窗里）；抛错也照记
                    //   （否则"每次都抛"的 handler 会显示 calls=0，被误读成"它很便宜"）。
                    if (impl.profile_on) {
                        const std::uint64_t profile_end_ns = lift::plugin::pluginNowNs();
                        recordProfile(impl, sub_profile_index, ProfileKind::Tick, profile_gen,
                                      profile_end_ns >= profile_start_ns
                                          ? profile_end_ns - profile_start_ns
                                          : 0);
                    }
                    impl.active_plugin = saved_active;
                    impl.active_plugin_index = saved_active_index;
                    impl.chain_step.active = false;  // next() 的窗口到此结束
                    impl.tick_writer = 0;
                    if (ret.isException()) {
                        std::string err;
                        qjs::takeException(impl.ctx, impl.origin, &err);
                        // ★ B-4：**摘整条订阅**（先删账、再撤 hook）—— v2 是 1 订阅 : 1 handler，
                        //   只摘 handler 会留下"永远不会跑、却算 Run 存活"的僵尸 ⇒ Run 永不收口。
                        impl.at_subs.erase(handle);
                        lift::instrHookRemove(handle);
                        if (impl.call_host_persistent != nullptr) {
                            impl.call_host_persistent->log(
                                "error", "指令点订阅回调失败（已撤订阅 at #" +
                                             std::to_string(sub_serial) + " hit #" +
                                             std::to_string(hits[i].hits) + "）：" + err);
                        }
                        truncated = true;
                        continue;
                    }
                    // ★ B-5：handler 返回 Promise ⇒ **忽略返回值** + 每条订阅一次性 warn
                    //   （`async` handler 的 `next()` 必然在链结束之后才跑 ⇒ 等于截断）。
                    if (JS_IsPromise(ret.raw())) {
                        const auto again = impl.at_subs.find(handle);
                        if (again != impl.at_subs.end() && !again->second.warned_async) {
                            again->second.warned_async = true;
                            if (impl.call_host_persistent != nullptr) {
                                impl.call_host_persistent->log(
                                    "warn", "at #" + std::to_string(sub_serial) +
                                                ": handler 返回 Promise（at 是同步链；next() 必须在 "
                                                "await 之前调用）");
                            }
                        }
                    }
                    // ★ B-2：不调 `next()` = 截断**后续 at 参与者**；二次调用在上面已幂等。
                    if (!impl.chain_step.continued) truncated = true;
                    continue;
                }
            }
        }
    } catch (...) {
        ok = false;
        local_err = impl.origin + ": 宿主异常（C++ exception at tick entry）";
    }
    if (js_called) {
        std::string drain_err;
        // ★ 同一预算窗内 drain（`cpu_deadline_ns` 仍 armed）—— 变异条目
        //   `plugin-drain-runInstrHits` 删的就是这一行，`plugin/drain-per-entry` 会红。
        const bool drained = drainPendingJobs(impl, &drain_err);
        if (!drained && ok) {
            ok = false;
            local_err = drain_err.empty() ? (impl.origin + ": microtask drain 失败") : drain_err;
        }
    }
    // ★ S2b：本入口 drain 出来的 continuation 可能让某个 task 完成 / 拒绝 ⇒ 同一入口检查 settle。
    if (impl.call_host != nullptr) settleTasks(impl, impl.call_host);
    // ★ 代际结束：Tick 在**本入口（含 drain）**内有效；之后任何 `local.*` 都是 stale。
    //   变异条目 `plugin-tick-stale` 删的就是这一行（`plugin/tick-stale` 会红）。
    impl.ticks.clear();
    const bool entry_overran = impl.overran;
    // ★ S2a 复审（S3）：tick 的预算窗到此结束 —— 把**外层入口**的 7 个字段原样放回（含 `overran`：
    //   tick 自己的超预算不升级成 Run 失败，也⛔ 不污染下一次回调的 `script()->overran()`）。
    impl.deadline_ns = prev_deadline_ns;
    impl.cpu_deadline_ns = prev_cpu_deadline_ns;
    impl.op_limit = prev_op_limit;
    impl.ops = prev_ops;
    impl.overran = prev_overran;
    impl.paused_ns = prev_paused_ns;
    impl.call_host = prev;
    // ★ F3：把**外层入口**的链状态 / Tick 表原样放回（正常档 prev = 空 / 未激活 ⇒ 与旧行为逐字相同）。
    //   `ticks` 已在本入口末尾 clear（代际结束）；这里只把嵌套时外层那份**值**搬回来。
    impl.ticks.merge(prev_ticks);
    impl.chain_step = prev_chain_step;
    impl.tick_writer = prev_tick_writer;

    if (!ok) {
        if (entry_overran) {
            local_err += "\n(plugin: tick 回调超出预算（deadline / op_limit）⇒ 已中断)";
        }
        // 入口级失败（组 Tick / next() / drain）：没有"哪一个 handler"可点名 ⇒ 一行通用 error。
        // ★ 带两个序号：`PluginHost::log` 对连续同文去重，不带序号会让第二次失败被吞掉。
        if (impl.call_host_persistent != nullptr) {
            impl.call_host_persistent->log(
                "error", "指令点入口失败（hit #" + std::to_string(hits[owner_first].hits) + " tick #" +
                             std::to_string(impl.next_tick_serial) + "）：" + local_err);
        }
    }
}

// ---- sink 的两个回调（由 `runtime/instr_hook.cpp` 在 probe / 摘条目时调）----
// ★ `on_hits` 最终由 AOT 生成代码的 `extern "C" lift_instr_hook` 调进来 ⇒ **一个异常都不许
//   穿出去**。这是本文件唯一"catch(...) 兜到最外层"的地方（sink 体内失败 = 一行 log，见上）。
void implOnInstrHits(void* user, const lift::InstrHit* hits, std::size_t count) {
    try {
        Impl* impl = static_cast<Impl*>(user);
        if (impl == nullptr || impl->ctx == nullptr) return;
        // ★ R1：probe 若不是在本实例的线程上跑（音频 feeder / 别的执行流），⛔ 不在上面跑 JS。
        if (std::this_thread::get_id() != impl->owner_thread) return;
        runInstrHits(*impl, hits, count);
    } catch (...) {
        // 没有任何观测面（连 log 都可能不可用）⇒ 静默吞掉：⛔ 绝不穿出 extern "C"。
    }
}

void implOnInstrReleased(void* user, std::uint32_t handle) {
    try {
        Impl* impl = static_cast<Impl*>(user);
        if (impl == nullptr || impl->ctx == nullptr) return;
        // ★ S2b-4（复审 S2-4）：`ctx.off` / `releaseRunHooks()` 会撤掉
        //   once 的**临时** hook。`runOnceResolve` / `runOnceTimeout` 是"先摘账再撤 hook"⇒ 到这里
        //   仍留在账里的条目一定是被**别人**撤掉的 ⇒ 必须 reject 那条 promise：
        //   否则正在 `await` 它的 task 永远 pending，而 deadline 已随条目消失 ⇒ Run **永不收口**
        //   （只能等 `--time-limit`），且 `hook.clear()` 是公开 API。
        //   ★ 不 fail Run：reason 交给 task 自己的 catch / `settleTasks`（拒绝原因点名清楚即可）。
        const auto it = impl->onces.find(handle);
        if (it != impl->onces.end()) {
            rejectOnceValue(impl->ctx, it->second.reject.raw(), "once 被清掉 / hook cleared");
            impl->onces.erase(it);
        }
        // ★ P1-fix S2：`ctx.waitAny` 的臂走同一条。**只在整组被外部清掉时 reject**（臂不在公开
        //   句柄里 ⇒ 外部清 = `hook.clear()` / owner release / `instrHookClear()`，都是**整组**）。
        //   逐条通知时先摘掉这条臂的映射，再看组里还有没有**活着的**臂（`instrHookStats` 仍能查到）；
        //   还有 ⇒ 继续等（别的臂仍可命中），没有 ⇒ reject 整组。
        //   ★ 正常结算（命中 / 超时）是"先摘两半账、再撤 hook"⇒ 这里查不到 ⇒ 不会二次 reject。
        const auto arm_it = impl->wait_any_arms.find(handle);
        if (arm_it != impl->wait_any_arms.end()) {
            const std::uint64_t serial = arm_it->second.serial;
            impl->wait_any_arms.erase(arm_it);
            const auto group = impl->wait_anys.find(serial);
            if (group != impl->wait_anys.end()) {
                bool any_live = false;
                for (const std::uint32_t h : group->second.handles) {
                    lift::InstrHookStatus st;
                    if (h != handle && lift::instrHookStats(h, &st)) {
                        any_live = true;
                        break;
                    }
                }
                if (!any_live) {
                    rejectOnceValue(impl->ctx, group->second.reject.raw(),
                                    "waitAny 被清掉 / hook cleared");
                    for (const std::uint32_t h : group->second.handles) {
                        impl->wait_any_arms.erase(h);
                    }
                    impl->wait_anys.erase(group);
                }
            }
        }
        // ★ 订阅的账（Run 收口 / `ctx.off` 都走这里）。
        impl->at_subs.erase(handle);
    } catch (...) {
    }
}

Value makeInputReceipt(JSContext* ctx, const lift::plugin::Receipt& receipt) {    return makeReceiptObject(ctx, receipt.accepted, receipt.accepted, false, receipt.code, receipt.seq,
                             receipt.id);
}

JSValue inputClickTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        const char* api = "tick.input.click";
        if (tickStaleError(ctx, this_val, implOf(ctx), api)) return JS_EXCEPTION;
        if (host == nullptr || !host->inputAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 IntentQueue（⛔ 不静默 no-op）", api);
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "%s(x, y, button?)", api);
        double x = 0.0;
        double y = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &x) || !qjs::toDouble(ctx, argv[1], &y) || !std::isfinite(x) ||
            !std::isfinite(y)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: x / y 必须是有限数字", api);
        }
        lift::MouseButton button = lift::MouseButton::Left;
        if (argc >= 3 && !JS_IsUndefined(argv[2])) {
            std::string text;
            if (!qjs::toString(ctx, argv[2], &text)) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "%s: button 必须是 'left' | 'right' | 'middle'", api);
            }
            if (text == "left") {
                button = lift::MouseButton::Left;
            } else if (text == "right") {
                button = lift::MouseButton::Right;
            } else if (text == "middle") {
                button = lift::MouseButton::Middle;
            } else {
                return JS_ThrowTypeError(ctx, "%s: button 只能是 'left' | 'right' | 'middle'", api);
            }
        }
        Value out = makeInputReceipt(ctx, host->inputClick(static_cast<int>(x), static_cast<int>(y), button));
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.input.click");
    }
}

JSValue jsTickInputClick(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return inputClickTrampoline(ctx, this_val, argc, argv);
}

JSValue inputMoveTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        const char* api = "tick.input.move";
        if (tickStaleError(ctx, this_val, implOf(ctx), api)) return JS_EXCEPTION;
        if (host == nullptr || !host->inputAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 IntentQueue（⛔ 不静默 no-op）", api);
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "%s(x, y)", api);
        double x = 0.0;
        double y = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &x) || !qjs::toDouble(ctx, argv[1], &y) || !std::isfinite(x) ||
            !std::isfinite(y)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: x / y 必须是有限数字", api);
        }
        Value out = makeInputReceipt(ctx, host->inputMove(static_cast<int>(x), static_cast<int>(y)));
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.input.move");
    }
}

JSValue jsTickInputMove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return inputMoveTrampoline(ctx, this_val, argc, argv);
}

bool parseButtonArg(JSContext* ctx, JSValueConst value, lift::MouseButton* out) {
    if (JS_IsUndefined(value)) return false;
    std::string text;
    if (!qjs::toString(ctx, value, &text)) {
        qjs::clearException(ctx);
        return false;
    }
    if (text == "left") {
        *out = lift::MouseButton::Left;
    } else if (text == "right") {
        *out = lift::MouseButton::Right;
    } else if (text == "middle") {
        *out = lift::MouseButton::Middle;
    } else {
        return false;
    }
    return true;
}

JSValue inputDownTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        const char* api = "tick.input.down";
        if (tickStaleError(ctx, this_val, implOf(ctx), api)) return JS_EXCEPTION;
        if (host == nullptr || !host->inputAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 IntentQueue（⛔ 不静默 no-op）", api);
        }
        lift::MouseButton button = lift::MouseButton::Left;
        if (argc < 1 || !parseButtonArg(ctx, argv[0], &button)) {
            return JS_ThrowTypeError(ctx, "%s(button)：button 只能是 'left' | 'right' | 'middle'", api);
        }
        Value out = makeInputReceipt(ctx, host->inputDown(button));
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.input.down");
    }
}

JSValue jsTickInputDown(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return inputDownTrampoline(ctx, this_val, argc, argv);
}

JSValue inputUpTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        const char* api = "tick.input.up";
        if (tickStaleError(ctx, this_val, implOf(ctx), api)) return JS_EXCEPTION;
        if (host == nullptr || !host->inputAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 IntentQueue（⛔ 不静默 no-op）", api);
        }
        lift::MouseButton button = lift::MouseButton::Left;
        if (argc < 1 || !parseButtonArg(ctx, argv[0], &button)) {
            return JS_ThrowTypeError(ctx, "%s(button)：button 只能是 'left' | 'right' | 'middle'", api);
        }
        Value out = makeInputReceipt(ctx, host->inputUp(button));
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: 回执对象写入失败", api);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.input.up");
    }
}

JSValue jsTickInputUp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return inputUpTrampoline(ctx, this_val, argc, argv);
}

JSValue inputStatusTrampoline(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        const char* api = "tick.input.status";
        if (tickStaleError(ctx, this_val, implOf(ctx), api)) return JS_EXCEPTION;
        if (host == nullptr || !host->inputAttached()) {
            return JS_ThrowTypeError(ctx, "%s: 宿主没有接 IntentQueue（⛔ 不静默 no-op）", api);
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "%s(id)", api);
        double d = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &d) || !std::isfinite(d) || d < 0.0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "%s: id 必须是非负数字", api);
        }
        const auto state = host->inputStatus(static_cast<std::uint64_t>(d));
        return qjs::newString(ctx, lift::ui::pluginInputStateName(state)).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "%s: 宿主异常（C++ exception at script boundary）",
                                 "tick.input.status");
    }
}

JSValue jsTickInputStatus(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return inputStatusTrampoline(ctx, this_val, argc, argv);
}

JSValue jsCtxReadGlobalGet(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr || !host->readWired()) {
            return JS_ThrowTypeError(ctx, "ctx.read.global.get: 宿主没有接 EngineRead（⛔ 不静默 no-op）");
        }
        if (argc < 2) return JS_ThrowTypeError(ctx, "ctx.read.global.get(kind, id)");
        lift::GlobalKind kind = lift::GlobalKind::Int;
        std::string why;
        if (!parseGlobalKindArg(ctx, argv[0], &kind, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.read.global.get: %s", why.c_str());
        }
        double d = 0.0;
        if (!qjs::toDouble(ctx, argv[1], &d) || !std::isfinite(d) || d < 0.0 || d > 4294967295.0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.read.global.get: id 必须是 0..0xFFFFFFFF 的数字");
        }
        lift::GlobalValue value;
        const char* code = nullptr;
        if (!host->readGlobal(kind, static_cast<std::uint32_t>(d), &value, &code)) {
            // ★ 读失败**响亮**（d.ts 没有错误通道 ⇒ TypeError 是唯一诚实的出口；⛔ 不返回 0 冒充读数）。
            return JS_ThrowTypeError(ctx, "ctx.read.global.get: 读失败（code=%s）",
                                     code != nullptr ? code : "unknown");
        }
        if (kind == lift::GlobalKind::Float) return qjs::newDouble(ctx, value.f64).take();
        // string：文本已在引擎层解成 UTF-8（`readGlobal` 的 text 字段）。⛔ 不在这里包 `HostPause`：
        // EngineRead 的合同是"同步、无暂停、便宜"（`guest_read.h` / `plugin-runtime.md` §4.4），
        // 且 op_limit 不因暂停而免（真上限靠调用方分块，见 design-review §3）。
        if (kind == lift::GlobalKind::String) return qjs::newString(ctx, value.text).take();
        return qjs::newInt64(ctx, static_cast<std::int64_t>(value.u32)).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.read.global.get: 宿主异常（C++ exception at script boundary）");
    }
}

// ---- ctx.ui（宿主本地 JS 状态；C2a 只建写入面）----
bool uiIdArg(JSContext* ctx, JSValueConst value, std::string* out) {
    if (!qjs::toString(ctx, value, out)) {
        qjs::clearException(ctx);
        return false;
    }
    return !out->empty();
}

JSValue jsCtxUiShow(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || argc < 1) return JS_ThrowTypeError(ctx, "ctx.ui.show(id, data?)");
        std::string id;
        if (!uiIdArg(ctx, argv[0], &id)) return JS_ThrowTypeError(ctx, "ctx.ui.show: id 必须是非空字符串");
        impl->ui_visible.insert(id);
        if (argc >= 2 && !JS_IsUndefined(argv[1])) {
            if (JS_SetPropertyStr(ctx, impl->ui_data.raw(), id.c_str(), JS_DupValue(ctx, argv[1])) < 0) {
                qjs::clearException(ctx);
                return JS_ThrowTypeError(ctx, "ctx.ui.show: 写状态失败");
            }
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.ui.show: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxUiHide(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || argc < 1) return JS_ThrowTypeError(ctx, "ctx.ui.hide(id)");
        std::string id;
        if (!uiIdArg(ctx, argv[0], &id)) return JS_ThrowTypeError(ctx, "ctx.ui.hide: id 必须是非空字符串");
        impl->ui_visible.erase(id);
        const JSAtom atom = JS_NewAtom(ctx, id.c_str());
        if (atom == JS_ATOM_NULL) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.ui.hide: 属性名创建失败");
        }
        const int rc = JS_DeleteProperty(ctx, impl->ui_data.raw(), atom, 0);
        JS_FreeAtom(ctx, atom);
        if (rc < 0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.ui.hide: 删除状态失败");
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.ui.hide: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxUiSet(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || argc < 2) return JS_ThrowTypeError(ctx, "ctx.ui.set(id, data)");
        std::string id;
        if (!uiIdArg(ctx, argv[0], &id)) return JS_ThrowTypeError(ctx, "ctx.ui.set: id 必须是非空字符串");
        if (JS_SetPropertyStr(ctx, impl->ui_data.raw(), id.c_str(), JS_DupValue(ctx, argv[1])) < 0) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.ui.set: 写状态失败");
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.ui.set: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxUiVisible(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || argc < 1) return JS_ThrowTypeError(ctx, "ctx.ui.visible(id)");
        std::string id;
        if (!uiIdArg(ctx, argv[0], &id)) return JS_ThrowTypeError(ctx, "ctx.ui.visible: id 必须是非空字符串");
        return qjs::newBool(ctx, impl->ui_visible.count(id) != 0).take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.ui.visible: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxUiGet(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || argc < 1) return JS_ThrowTypeError(ctx, "ctx.ui.get(id)");
        std::string id;
        if (!uiIdArg(ctx, argv[0], &id)) return JS_ThrowTypeError(ctx, "ctx.ui.get: id 必须是非空字符串");
        // ★ 不存在 ⇒ `undefined`（d.ts 的 `T | undefined`；⛔ 不编 `null`）。
        return JS_GetPropertyStr(ctx, impl->ui_data.raw(), id.c_str());
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.ui.get: 宿主异常（C++ exception at script boundary）");
    }
}

// ---- ctx.log / profile / fail / finish / quit / exit ----
JSValue jsCtxLog(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) return JS_ThrowTypeError(ctx, "ctx.log: 不在插件回调里");
        if (argc < 2) return JS_ThrowTypeError(ctx, "ctx.log(level, message, data?)");
        std::string level;
        std::string message;
        if (!qjs::toString(ctx, argv[0], &level) || !qjs::toString(ctx, argv[1], &message)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.log: level / message 必须能转成字符串");
        }
        // ★ `data`（第三个参数）**不进日志行**：一行一条是硬要求（合同 §4.10）；结构化数据由插件
        //   自己决定要不要先 `String(...)`。⇒ 这里只记 message（有界 + 去重由宿主做）。
        host->log(level.c_str(), message);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.log: 宿主异常（C++ exception at script boundary）");
    }
}

// =====================================================================================
// S3 · 独立全局 `log`（**只有插件装载路径**；⛔ 不给 classic HUD / 内部 hud 回退装）
//
// 需求（`REQ-01M8EKFS5HSQFP93T19JDD50ZD` §类型）："`log`：独立全局（info/warn/error/debug），
// timeout/render/tick 都可用的"。
//
//   globalThis.log = {
//     info(msg, data?) / warn(msg, data?) / error(msg, data?) / debug(msg, data?),
//   }
//
// · **形状**：对象 + 四个方法；`msg` 非字符串 ⇒ 先 `String(msg)`（与 `ctx.log` 的 `data`
//   口径一致：`data` 当前**不进日志行** —— 一行一条是硬要求）。
// · **底层**：复用 `PluginCallHost::log`（`call_host_persistent`；**不判 `inCallback()`**）⇒
//   与 `ctx.log` / `tick.log` 同一份格式化 / 去重 / 上限（⛔ 不复制第二套）。
// · **可用范围**：`start` / `onTrigger`（`call_host` 非空）、tick handler（`runInstrHits`）、
//   `render`（`renderFrame`）、timeout/pump 的 continuation（`pumpImpl`）—— 四处都设了
//   `impl.call_host`。`call_host == nullptr`（不该发生）⇒ TypeError，⛔ 静默 no-op。
// · **装成不可写 / 不可配置**（`defineReadOnly`）：插件写 `log = …` 在 module strict 下
//   TypeError；`const log = …` 只是模块内 shadow（不影响本全局）。
// · **安装点 = `makeQuickJsPlugin`（装载路径）**，⛔ 不是 `createImpl` —— 后者也是
//   `QuickJsRuntime::load`（classic / module 的内部 hud 回退）的装配点 ⇒ 装在那里会把全局
//   泄给非插件路径。判据是**装载路径**，不是"有没有 render"。
// =====================================================================================

/** 四个方法共用的写口：`level` 固定、`msg` 先 `String`、`data` 丢弃、底层 = 宿主 `log`。 */
JSValue globalLogWrite(JSContext* ctx, int argc, JSValueConst* argv, const char* level) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) {
            // 不该发生（插件路径永远有宿主来路）；⛔ 不静默 no-op。
            return JS_ThrowTypeError(ctx, "log.%s: 不在插件上下文里（没有宿主来路）", level);
        }
        // `msg` 非字符串 ⇒ `String(msg)`（缺省实参 = `undefined` ⇒ "undefined"）；
        // `data`（第二个实参）不进日志行 —— 与 `ctx.log` 同一口径。
        std::string message;
        if (!qjs::toString(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, &message)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "log.%s: message 必须能转成字符串", level);
        }
        host->log(level, message);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "log.%s: 宿主异常（C++ exception at script boundary）", level);
    }
}

JSValue jsGlobalLogInfo(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    return globalLogWrite(ctx, argc, argv, "info");
}

JSValue jsGlobalLogWarn(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    return globalLogWrite(ctx, argc, argv, "warn");
}

JSValue jsGlobalLogError(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    return globalLogWrite(ctx, argc, argv, "error");
}

JSValue jsGlobalLogDebug(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    return globalLogWrite(ctx, argc, argv, "debug");
}

/** 把 `globalThis.log` 装上（**只在 `makeQuickJsPlugin` 调**；见上面的头注）。 */
bool installGlobalLog(Impl& impl, std::string* err) {
    JSContext* ctx = impl.ctx;
    Value global = qjs::getGlobalObject(ctx);
    if (global.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 取 globalThis 失败";
        return false;
    }
    Value log_obj = qjs::newObject(ctx);
    if (log_obj.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 分配 log 对象失败";
        return false;
    }
    bool ok = setFunction(ctx, log_obj.raw(), "info", jsGlobalLogInfo, 2, err) &&
              setFunction(ctx, log_obj.raw(), "warn", jsGlobalLogWarn, 2, err) &&
              setFunction(ctx, log_obj.raw(), "error", jsGlobalLogError, 2, err) &&
              setFunction(ctx, log_obj.raw(), "debug", jsGlobalLogDebug, 2, err);
    // ★ 不可写 / 不可配置（`defineReadOnly` = ENUMERABLE，缺 WRITABLE / CONFIGURABLE）。
    //   变异条目（`what` 含 `installGlobalLog`）删的就是下一行；`plugin/global-log` 会红。
    if (ok) ok = defineReadOnly(ctx, global.raw(), "log", std::move(log_obj));
    if (!ok && err != nullptr && err->empty()) *err = "quickjs: 装 globalThis.log 失败";
    return ok;
}

// =====================================================================================
// C1a · `registerPlugin({ settings })` 的收集与归一（**唯一一份**；旧 JS `registerSettings` 已退役）
//
// 分级（design-review P0-4）：
//   · `settings` 不是对象（且不是 undefined）⇒ **装载失败**（唯一的失败面；点名插件与 settings）。
//   · spec 级 required（domain 非空 string / title string / entries 是 object 且非 array）失败
//     ⇒ 丢整条 spec + warning；注册 / 装载仍成功（`spec.domain` 留空，只携带 warnings）。
//   · entry 级 required（type ∈ {bool,number} / label string）失败 ⇒ 丢该条 + warning。
//   · optional（owner / live / default / min / max / step）失败 ⇒ 丢该字段 + warning。
// ★ 所有 warning 收进 spec：module 求值期 `log` 不可用（`call_host_persistent` 还没接），在这里调
//   `log.warn` 会抛 TypeError 把"坏条目只 warn"升级成装载失败。宿主 sync 时用显式插件名打 stderr。
// =====================================================================================
bool jsToConfigValue(JSContext* ctx, JSValueConst value, std::size_t depth, std::size_t* nodes,
                     HostPause* pause, lift::plugin::ConfigValue* out, std::string* why);

bool readSettingsSpec(JSContext* ctx, JSValueConst plugin_obj, const std::string& name,
                      std::optional<lift::ui::PluginSettingsSpec>* out) {
    Value raw = qjs::getProperty(ctx, plugin_obj, "settings");
    if (raw.isException()) return false;
    if (raw.isUndefined()) return true;
    if (!raw.isObject() || JS_IsArray(raw.raw())) {
        JS_ThrowTypeError(ctx, "registerPlugin('%s'): `settings` 必须是对象", name.c_str());
        return false;
    }

    // undefined / null = 没写（`present=false`）；false 返回 = 读值抛错或类型不符（异常已清）。
    const auto readText = [&](JSValueConst obj, const char* key, bool* present,
                              std::string* text) -> bool {
        *present = false;
        Value v = qjs::getProperty(ctx, obj, key);
        if (v.isException()) {
            qjs::clearException(ctx);
            return false;
        }
        if (v.isUndefined() || v.isNull()) return true;
        *present = true;
        if (!v.isString()) return false;
        if (!qjs::toString(ctx, v.raw(), text)) {
            qjs::clearException(ctx);
            return false;
        }
        return true;
    };

    lift::ui::PluginSettingsSpec spec;
    bool present = false;
    std::string domain;
    if (!readText(raw.raw(), "domain", &present, &domain) || !present || domain.empty()) {
        spec.warnings.push_back("`settings.domain` 必须是非空字符串 ⇒ 丢弃整条 settings 声明");
        out->emplace(std::move(spec));
        return true;
    }
    std::string title;
    if (!readText(raw.raw(), "title", &present, &title) || !present) {
        spec.warnings.push_back("`settings.title` 必须是字符串 ⇒ 丢弃整条 settings 声明");
        out->emplace(std::move(spec));
        return true;
    }
    Value entries_v = qjs::getProperty(ctx, raw.raw(), "entries");
    if (entries_v.isException()) {
        qjs::clearException(ctx);
        spec.warnings.push_back("读取 `settings.entries` 失败 ⇒ 丢弃整条 settings 声明");
        out->emplace(std::move(spec));
        return true;
    }
    if (!entries_v.isObject() || JS_IsArray(entries_v.raw())) {
        spec.warnings.push_back("`settings.entries` 必须是对象（不是数组）⇒ 丢弃整条 settings 声明");
        out->emplace(std::move(spec));
        return true;
    }

    // ---- spec 级 optional：owner / live（失败只丢该字段）----
    bool owner_present = false;
    std::string owner;
    if (readText(raw.raw(), "owner", &owner_present, &owner)) {
        // 空串 = 不写（页面回退旧的 <title>）。
        if (owner_present && !owner.empty()) spec.owner = std::move(owner);
    } else {
        spec.warnings.push_back("`settings.owner` 必须是非空字符串 ⇒ 丢弃该字段");
    }
    bool live_present = false;
    std::string live;
    if (!readText(raw.raw(), "live", &live_present, &live)) {
        spec.live = "restart";
        spec.warnings.push_back(
            "`settings.live` 必须是 \"frame\" / \"run\" / \"restart\" ⇒ 归一为 restart");
    } else if (!live_present || live == "restart") {
        spec.live = "restart";
    } else if (live == "frame" || live == "run") {
        spec.live = std::move(live);
    } else {
        spec.warnings.push_back("`settings.live` 只认 \"frame\" / \"run\" / \"restart\"（收到 \"" +
                                live + "\"）⇒ 归一为 restart");
        spec.live = "restart";
    }

    // ---- entries：逐条归一（坏条目只丢自己）----
    JSPropertyEnum* table = nullptr;
    std::uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &table, &count, entries_v.raw(),
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        qjs::clearException(ctx);
        spec.warnings.push_back("读取 `settings.entries` 的属性失败 ⇒ 丢弃整条 settings 声明");
        out->emplace(std::move(spec));
        return true;
    }
    // optional 数字：缺失 / null = 不写；非有限数字 ⇒ 丢该字段 + warn。
    const auto readFinite = [&](JSValueConst obj, const char* field, std::optional<double>* value,
                                const std::string& key) {
        Value v = qjs::getProperty(ctx, obj, field);
        if (v.isException()) {
            qjs::clearException(ctx);
            spec.warnings.push_back("entries['" + key + "']." + field + " 读取失败 ⇒ 丢弃该字段");
            return;
        }
        if (v.isUndefined() || v.isNull()) return;
        double d = 0.0;
        if (!v.isNumber() || !qjs::toDouble(ctx, v.raw(), &d) || !std::isfinite(d)) {
            qjs::clearException(ctx);
            spec.warnings.push_back("entries['" + key + "']." + field +
                                    " 必须是有限数字 ⇒ 丢弃该字段");
            return;
        }
        *value = d;
    };
    for (std::uint32_t i = 0; i < count; ++i) {
        const char* raw_key = JS_AtomToCString(ctx, table[i].atom);
        if (raw_key == nullptr) {
            qjs::clearException(ctx);
            spec.warnings.push_back("`settings.entries` 的 key 读取失败 ⇒ 丢弃该条目");
            continue;
        }
        std::string key(raw_key);
        JS_FreeCString(ctx, raw_key);
        Value ev = qjs::getProperty(ctx, entries_v.raw(), key.c_str());
        if (ev.isException()) {
            qjs::clearException(ctx);
            spec.warnings.push_back("entries['" + key + "'] 读取失败 ⇒ 丢弃该条目");
            continue;
        }
        if (!ev.isObject() || JS_IsArray(ev.raw())) {
            spec.warnings.push_back("entries['" + key + "'] 必须是对象 ⇒ 丢弃该条目");
            continue;
        }
        lift::ui::PluginSettingsEntry entry;
        entry.key = key;
        bool type_present = false;
        std::string type_text;
        if (!readText(ev.raw(), "type", &type_present, &type_text) || !type_present ||
            (type_text != "bool" && type_text != "number")) {
            spec.warnings.push_back("entries['" + key +
                                    "'].type 必须是 \"bool\" / \"number\" ⇒ 丢弃该条目");
            continue;
        }
        entry.type = type_text == "bool" ? lift::ui::PluginSettingType::Bool
                                         : lift::ui::PluginSettingType::Number;
        bool label_present = false;
        if (!readText(ev.raw(), "label", &label_present, &entry.label) || !label_present) {
            spec.warnings.push_back("entries['" + key + "'].label 必须是字符串 ⇒ 丢弃该条目");
            continue;
        }
        // ★ `default: null` 是**存在值**（`ConfigValue::null()`），不是缺失。
        Value default_v = qjs::getProperty(ctx, ev.raw(), "default");
        if (default_v.isException()) {
            qjs::clearException(ctx);
            spec.warnings.push_back("entries['" + key + "'].default 读取失败 ⇒ 丢弃该字段");
        } else if (!default_v.isUndefined()) {
            lift::plugin::ConfigValue converted;
            std::size_t nodes = 0;
            std::string why;
            // ★ 复用**唯一**一份递归转换（⛔ 不复制第二份）：它已拒绝 function / symbol / bigint、
            //   NaN / Infinity、深度 / 节点超限。
            if (jsToConfigValue(ctx, default_v.raw(), 1, &nodes, nullptr, &converted, &why)) {
                entry.default_value = std::move(converted);
            } else {
                qjs::clearException(ctx);
                spec.warnings.push_back("entries['" + key + "'].default 非法（" + why +
                                        "）⇒ 丢弃该字段");
            }
        }
        readFinite(ev.raw(), "min", &entry.min, key);
        readFinite(ev.raw(), "max", &entry.max, key);
        readFinite(ev.raw(), "step", &entry.step, key);
        spec.entries.push_back(std::move(entry));
    }
    JS_FreePropertyEnum(ctx, table, count);

    spec.domain = std::move(domain);
    spec.title = std::move(title);
    out->emplace(std::move(spec));
    return true;
}

// =====================================================================================
// v2 最终 · 全局 `registerPlugin(obj)`（**只有一个 QJS context**；module 顶层调用）
//
//   registerPlugin({ name: "adv-jp-hover", start(ctx) {…}, render(rctx) {…}, settings: {…} });
//
// · `name` 必填非空 string（readout / 错误归属）；`start` / `render` / `settings` 都可选，
//   至少一个。
// · 收集顺序 = module 求值顺序。依赖 = 普通 ESM `import`（引擎按归一化名去重 / 求值）。
// · `onTrigger` / `initialState` 仍是已删除的 v1 成员 ⇒ 响亮错误（⛔ 静默忽略）。
// · 内置 `settings` module 求值期间置 `register_builtin` ⇒ 那些注册项只影响 `callbacks()` 诊断。
// =====================================================================================
JSValue jsGlobalRegisterPlugin(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr) {
            return JS_ThrowTypeError(ctx, "registerPlugin: 不在插件上下文里（没有宿主来路）");
        }
        if (argc < 1 || !JS_IsObject(argv[0])) {
            return JS_ThrowTypeError(ctx, "registerPlugin(obj): 参数必须是一个对象");
        }
        Value name_v = qjs::getProperty(ctx, argv[0], "name");
        if (name_v.isException()) return JS_EXCEPTION;
        std::string name;
        if (!JS_IsString(name_v.raw()) || !qjs::toString(ctx, name_v.raw(), &name)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "registerPlugin: `name` 必须是非空字符串");
        }
        if (name.empty()) {
            return JS_ThrowTypeError(ctx, "registerPlugin: `name` 必须是非空字符串");
        }
        const auto readMember = [&](const char* key, Value* out, bool* present) -> bool {
            Value v = qjs::getProperty(ctx, argv[0], key);
            if (v.isException()) return false;
            if (v.isUndefined() || v.isNull()) {
                *present = false;
                return true;
            }
            if (!v.isFunction()) {
                JS_ThrowTypeError(ctx, "registerPlugin('%s'): `%s` 必须是函数", name.c_str(), key);
                return false;
            }
            *present = true;
            *out = std::move(v);
            return true;
        };
        Impl::PluginRegistration reg;
        reg.name = name;
        reg.builtin = impl->register_builtin;
        if (!readMember("start", &reg.start, &reg.has_start)) return JS_EXCEPTION;
        if (!readMember("render", &reg.render, &reg.has_render)) return JS_EXCEPTION;
        // ★ C1a：`settings` 在 module 顶层归一（**不调 start**）。非 object ⇒ 唯一的装载失败面；
        //   坏 spec / 坏条目只丢自己 + 把 warning 收进 spec（这里**不能**调 log）。
        if (!readSettingsSpec(ctx, argv[0], name, &reg.settings)) return JS_EXCEPTION;
        // v1 成员已删除：出现即装载失败（⛔ 装上但永不回调）。
        for (const char* legacy_key : {"onTrigger", "initialState"}) {
            Value legacy = qjs::getProperty(ctx, argv[0], legacy_key);
            if (legacy.isException()) return JS_EXCEPTION;
            if (!legacy.isUndefined() && !legacy.isNull()) {
                return JS_ThrowTypeError(ctx, "registerPlugin('%s'): `%s` 已删除（v1 兼容层）", name.c_str(),
                                         legacy_key);
            }
        }
        // 只声明 settings 也合法（`settings` 成员在、哪怕整条被丢弃 —— 注册仍成功）。
        if (!reg.has_start && !reg.has_render && !reg.settings.has_value()) {
            return JS_ThrowTypeError(
                ctx, "registerPlugin('%s'): 至少要提供 start / render / settings 之一", name.c_str());
        }
        impl->plugins.push_back(std::move(reg));
        // ★ per-plugin profile：账与注册项**同一处**分配 ⇒ `profile_slots.size() == plugins.size()`
        //   是结构保证（⛔ 不在装载末尾 `resize` —— 那要求"装载后不再注册"，只是今天的事实）。
        //   关着时不建槽（一个字节都不碰）。
        if (impl->profile_on) impl->profile_slots.emplace_back();
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "registerPlugin: 宿主异常（C++ exception at script boundary）");
    }
}

/** 把 `globalThis.registerPlugin` 装上（**只在插件装载路径**；module 求值之前）。 */
bool installGlobalRegisterPlugin(Impl& impl, std::string* err) {
    JSContext* ctx = impl.ctx;
    Value global = qjs::getGlobalObject(ctx);
    if (global.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 取 globalThis 失败";
        return false;
    }
    Value fn(ctx, JS_NewCFunction(ctx, jsGlobalRegisterPlugin, "registerPlugin", 1));
    if (fn.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = "quickjs: 分配 globalThis.registerPlugin 失败";
        return false;
    }
    if (!defineReadOnly(ctx, global.raw(), "registerPlugin", std::move(fn))) {
        if (err != nullptr) *err = "quickjs: 装 globalThis.registerPlugin 失败";
        return false;
    }
    return true;
}

JSValue jsCtxProfileBegin(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        // ★ P0：门 = Run 侧入口（与 `once` / `at` / `delay` 同一条）。render 面有**自己**的
        //   `jsRenderProfileBegin`（见下），⛔ 不复用这一份。
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.profile.begin: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        std::string label;
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !qjs::toString(ctx, argv[0], &label)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: label 必须能转成字符串");
        }
        std::string why;
        if (!host->profileBegin(label, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: %s", why.c_str());
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.profile.begin: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxProfileEnd(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.profile.end: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        std::string why;
        // ★ **宿主调用暂停**（`REQ-01M86VRT1YP53CJS0M885FCCJM`）：`profile.end` 是**宿主能力** ——
        //   它在这里生成窗口报告文本并写系统剪贴板（`AotHost::endWindowText`），实测 2.5–2.9 ms CPU
        //   ⇒ 不算用户 JS 的 2 ms（`runtime/budget.h` 头注的同一原则）。RAII：异常路径也减。
        bool ok = false;
        {
            HostPause pause(implOf(ctx));
            ok = host->profileEnd(&why);
        }
        if (!ok) return JS_ThrowTypeError(ctx, "ctx.profile.end: %s", why.c_str());
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.profile.end: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// per-plugin profile · `ctx.profile.plugins()` / `ctx.profile.resetPlugins()`（**只 RunCtx**）
//
// ★ 门 = `runSideAllowed`（与 `ctx.profile.begin/end` 同一条）**且** `Impl::profile_on`。
//   关着 ⇒ **TypeError**（⛔ 不返回 [] / 一片 0 —— 那会把"忘了加 --plugin-profile"读成
//   "所有插件都不耗时"）。
// ★ 返回数组**每次调用新建**（scenario 别每帧调；耗时随注册项数线性）。
// ★ 计数范围 = **已结算**的样本；当前正在执行的那一次不在里面（它在窗口关闭时才入账）。
// =======================================================================================

// `ProfileStat` → JS 只读对象（`{calls,totalNs,maxNs,lastNs}`；单位纳秒，⛔ 不折算）。
Value makeProfileCounters(JSContext* ctx, const ProfileStat& stat) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    const bool ok =
        defineReadOnly(ctx, obj.raw(), "calls", qjs::newDouble(ctx, static_cast<double>(stat.calls))) &&
        defineReadOnly(ctx, obj.raw(), "totalNs",
                       qjs::newDouble(ctx, static_cast<double>(stat.total_ns))) &&
        defineReadOnly(ctx, obj.raw(), "maxNs", qjs::newDouble(ctx, static_cast<double>(stat.max_ns))) &&
        defineReadOnly(ctx, obj.raw(), "lastNs",
                       qjs::newDouble(ctx, static_cast<double>(stat.last_ns)));
    if (!ok) return Value::exception(ctx);
    return obj;
}

// 一个注册项的一行（`{index,name,builtin,start,tick,render}`；顺序 = `plugins` 顺序）。
Value makeProfileRow(JSContext* ctx, std::size_t index, const Impl::PluginRegistration& reg,
                     const ProfileSlot& slot) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    bool ok = defineReadOnly(ctx, obj.raw(), "index",
                             qjs::newDouble(ctx, static_cast<double>(index))) &&
              defineReadOnly(ctx, obj.raw(), "name", qjs::newString(ctx, reg.name)) &&
              defineReadOnly(ctx, obj.raw(), "builtin", qjs::newBool(ctx, reg.builtin));
    if (ok) {
        Value start = makeProfileCounters(ctx, slot.start);
        Value tick = makeProfileCounters(ctx, slot.tick);
        Value render = makeProfileCounters(ctx, slot.render);
        ok = !start.isException() && !tick.isException() && !render.isException() &&
             defineReadOnly(ctx, obj.raw(), "start", std::move(start)) &&
             defineReadOnly(ctx, obj.raw(), "tick", std::move(tick)) &&
             defineReadOnly(ctx, obj.raw(), "render", std::move(render));
    }
    if (!ok) {
        qjs::clearException(ctx);
        return Value::exception(ctx);
    }
    return obj;
}

JSValue jsCtxProfilePlugins(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/,
                            JSValueConst* /*argv*/) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.profile.plugins: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (!impl->profile_on) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.profile.plugins: per-plugin profile 没开（缺 --plugin-profile）");
        }
        Value arr = newArray(ctx);
        if (arr.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowInternalError(ctx, "ctx.profile.plugins: 分配返回数组失败");
        }
        bool ok = true;
        for (std::size_t i = 0; i < impl->plugins.size() && ok; ++i) {
            // 结构不变量：开着时两个向量等长；不一致也只返回"没有账"的行（⛔ 不猜）。
            const ProfileSlot empty{};
            const ProfileSlot& slot = i < impl->profile_slots.size() ? impl->profile_slots[i] : empty;
            Value row = makeProfileRow(ctx, i, impl->plugins[i], slot);
            if (row.isException()) {
                ok = false;
                break;
            }
            ok = setElement(ctx, arr.raw(), static_cast<std::uint32_t>(i), std::move(row));
        }
        if (!ok) {
            qjs::clearException(ctx);
            return JS_ThrowInternalError(ctx, "ctx.profile.plugins: 组返回数组失败");
        }
        return arr.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.profile.plugins: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxProfileReset(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/,
                         JSValueConst* /*argv*/) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.profile.resetPlugins: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (!impl->profile_on) {
            return JS_ThrowTypeError(
                ctx, "ctx.profile.resetPlugins: per-plugin profile 没开（缺 --plugin-profile）");
        }
        // ★ 只清账 + ++generation，**不动 vector 尺寸**（结构不变量）；跨代样本由 `recordProfile` 丢弃。
        //   ⛔ 不"强制结算正在跑的窗口"（那会把半截样本记进新代 ⇒ `calls` 从 0 变 1）。
        for (ProfileSlot& slot : impl->profile_slots) slot = ProfileSlot{};
        ++impl->profile_generation;
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx,
                                 "ctx.profile.resetPlugins: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// S2 · `RenderCtx.profile`（`ctx.profile.begin/end` 在 **render** 里）
// ★ `begin(label?)` 是 `void`（失败 = TypeError，与 RunCtx 同形）；**`end()` 返回结果对象**
//   `{ok, text, error}`（与旧 UiScript 的 `host.profileEnd()` 同形）—— S2 复审 I3：HUD 要判报告
//   文本里的 `INVALID` token ⇒ 文本必须回 JS，⛔ 不能只写 stdout。
// ★ ⛔ 不复用 `jsCtxProfile*`：那两个走 `runSideAllowed`（render 里 `in_run_entry == false`），
//   而本份判 `impl.current != nullptr`（render 的判据）—— 两条门正交，见
//   `plugin/render-stored-runctx-rejected`。
// ★ `end` 同样走 `HostPause`（宿主的报告 / 剪贴板成本不算用户 JS；同一口径）。
// =======================================================================================
JSValue jsRenderProfileBegin(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: 只能在 render() 内调用");
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: 宿主没有接插件回调桥（⛔ 不静默 no-op）");
        }
        std::string label;
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !qjs::toString(ctx, argv[0], &label)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: label 必须能转成字符串");
        }
        std::string why;
        if (!host->profileBegin(label, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.profile.begin: %s", why.c_str());
        }
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.profile.begin: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsRenderProfileEnd(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.profile.end: 只能在 render() 内调用");
        }
        lift::ui::PluginCallHost* host = callHost(ctx);
        if (host == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.profile.end: 宿主没有接插件回调桥（⛔ 不静默 no-op）");
        }
        std::string text;
        std::string why;
        bool ok = false;
        {
            HostPause pause(impl);
            // ★ S2 复审 I3：**不打印**的报告版本 ⇒ 文本回给 HUD（判 `INVALID` 那一态）。
            ok = host->profileEndText(&text, &why);
        }
        // ★ 与旧 UiScript 的 `host.profileEnd()` **同形**：`{ok,text,error}`（失败也是结果对象，
        //   ⛔ 不抛 —— "没有打开的窗口"是用户可见的正常状态；HUD 要画"失败"并继续）。
        Value out = makeProfileEndResult(ctx, ok, text, why);
        if (out.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.profile.end: 结果对象写入失败");
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.profile.end: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxFail(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.fail: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        std::string name;
        std::string reason;
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0]) &&
            !qjs::toString(ctx, argv[0], &name)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.fail: name 必须能转成字符串");
        }
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]) &&
            !qjs::toString(ctx, argv[1], &reason)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.fail: reason 必须能转成字符串");
        }
        host->fail(name, reason);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.fail: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxFinish(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.finish: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "ctx.finish(exitCode, reason?)");
        double code = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &code) || !std::isfinite(code)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.finish: exitCode 必须是有限数字");
        }
        std::string reason;
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]) &&
            !qjs::toString(ctx, argv[1], &reason)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.finish: reason 必须能转成字符串");
        }
        host->finish(static_cast<int>(code), reason);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.finish: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxQuit(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.quit: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        std::string reason;
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0]) &&
            !qjs::toString(ctx, argv[0], &reason)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.quit: reason 必须能转成字符串");
        }
        host->quit(reason);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.quit: 宿主异常（C++ exception at script boundary）");
    }
}

// ★ 第四个出口（2026-12-01，`IMPLEMENT(b)`）：`ctx.exit(code, reason?)` = 结束本 Run **并**请求
//   宿主在**下一个块边界**停机（停因 `plugin-exit`）。与 `quit` 的区别只有 verdict：
//   `code == 0` ⇒ 正常结局 / 宿主 exit 0；`code != 0` ⇒ 非正常结局 / 宿主 exit 2
//   （`runtime/guest_exit.h` 的既有口径；code 数值进 `detail` 与 stderr，不丢）。
//   ★ 门 = 与 `quit` 完全相同（`runSideAllowed`：Run 回调 / task continuation / 泵）。
//   ★ `code` 收窄到 `0..255` 的整数（比 `finish` 的"有限数字"更窄）：它是 verdict，不是自由读数。
JSValue jsCtxExit(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.exit: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 1) return JS_ThrowTypeError(ctx, "ctx.exit(code, reason?)");
        double code = 0.0;
        if (!qjs::toDouble(ctx, argv[0], &code) || !std::isfinite(code) || code < 0.0 ||
            code > 255.0 || code != static_cast<double>(static_cast<int>(code))) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.exit: code 必须是 0..255 的整数");
        }
        std::string reason;
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]) &&
            !qjs::toString(ctx, argv[1], &reason)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.exit: reason 必须能转成字符串");
        }
        host->exit(static_cast<int>(code), reason);
        return JS_UNDEFINED;
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.exit: 宿主异常（C++ exception at script boundary）");
    }
}

// ★ `ctx.appdata.stat(rel)`：同步返回结果对象（`AppDataStat`）；`rel` 不是字符串 ⇒ TypeError。
//   ★ **宿主段包 `HostPause`**：stat 是宿主 I/O（网络盘 / 杀软可能 ms 级），⛔ 不算用户 JS 的 2 ms
//     （与 `ctx.profile.end` 同一原则）。RAII ⇒ trampoline 的异常路径也减。
//   ★ `exists / isFile / isDir / size` 是**可选字段**：只有 `exists=true` 才给 isFile/isDir；
//     `size` 只在 isFile 且 file_size 成功时给；`error` 只在非 None 时给（⛔ 不把 errno 漏出去）。
JSValue jsCtxAppDataStat(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.appdata.stat: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.appdata.stat(rel): rel 必须是字符串（相对 appdata 根）");
        }
        std::string rel;
        if (!qjs::toString(ctx, argv[0], &rel)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.appdata.stat: rel 读取失败");
        }
        lift::plugin::AppDataStat st;
        {
            HostPause pause(implOf(ctx));
            st = host->appDataStat(rel);
        }
        Value out = qjs::newObject(ctx);
        if (out.isException()) return out.take();
        bool ok = defineReadOnly(ctx, out.raw(), "exists", qjs::newBool(ctx, st.exists));
        if (ok && st.exists) {
            ok = defineReadOnly(ctx, out.raw(), "isFile", qjs::newBool(ctx, st.is_file));
            if (ok) ok = defineReadOnly(ctx, out.raw(), "isDir", qjs::newBool(ctx, st.is_dir));
            if (ok && st.is_file && st.has_size) {
                ok = defineReadOnly(ctx, out.raw(), "size", qjs::newDouble(ctx, static_cast<double>(st.size)));
            }
        }
        if (ok && st.error != lift::plugin::AppDataStatError::None) {
            ok = defineReadOnly(ctx, out.raw(), "error",
                                qjs::newString(ctx, lift::plugin::appDataStatErrorName(st.error)));
        }
        if (!ok) {
            qjs::clearException(ctx);
            return JS_EXCEPTION;
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.appdata.stat: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// `ctx.patch`（B 片）：ADV 日文反查索引的 RunCtx 面
//
// 合同：`docs/03-emulator/plugin-runtime.md`；索引真源 = `tools/adv-overlay-index.md`。
// 形状：`{ available, reason?, lookup(script,pos), group(script,id) }`（d.ts 的 `PatchApi`）。
// `group()` 的一页 = `{id, japanese, furigana, tokens, font, sites}`：`tokens` 是 v2 起的主字段
// （按基线页内行序的 `{kind:"text",text}` / `{kind:"ruby",word,reading}`；v3 加 `{kind:"line"}`），
// `font` 是 v3 的字体元数据（`fontSize` / `rubySize` / `mainColor` / `subColor`，颜色只给 raw / global 引用），
// `japanese` / `furigana` 是兼容投影（只有 show-text / 只有振り仮名；⛔ 插件别再 `japanese.join("")`，那会丢主词）。
//
// ★ 只 RunCtx：两个 trampoline 都过 `runSideAllowed`（存下来的 RunCtx 在 render 里 TypeError）。
// ★ 参数类型错 ⇒ TypeError（script 非空 string、pos/id 是 uint32）；索引不可用 ⇒ `undefined`
//   （⛔ 不抛 —— "没有索引"是正常状态，与"参数写错"必须分开）。
// ★ 宿主段包 `HostPause`（同 `ctx.appdata.stat`）：懒加载 + JSON parse 是宿主 I/O，不计用户 2 ms。
// ★ 返回的 group 是**拷贝**（`PatchGroup` 由宿主填完交出去）：之后宿主清缓存也不会悬垂。
// =======================================================================================

// `script` 参数：必须是**非空字符串**（⛔ 不收 `String(x)` 强转的数字 / 对象）。
bool readPatchScriptArg(JSContext* ctx, JSValueConst v, std::string* out) {
    if (!JS_IsString(v)) return false;
    if (!qjs::toString(ctx, v, out)) {
        qjs::clearException(ctx);
        return false;
    }
    return !out->empty();
}

// `pos` / `id` 参数：必须是非负**整数**且 <= 0xFFFFFFFF（1.5 / -1 / NaN / 字符串都 ⇒ TypeError）。
bool readPatchU32Arg(JSContext* ctx, JSValueConst v, std::uint32_t* out) {
    // ★ 先判**数字**：`qjs::toDouble` 走 ToNumber ⇒ `"100"` 会被静默接受；d.ts 是 number。
    if (!JS_IsNumber(v)) return false;
    double d = 0.0;
    if (!qjs::toDouble(ctx, v, &d) || !std::isfinite(d) || d < 0.0 || d > 4294967295.0 ||
        std::trunc(d) != d) {
        qjs::clearException(ctx);
        return false;
    }
    *out = static_cast<std::uint32_t>(d);
    return true;
}

bool appendArrayValue(JSContext* ctx, JSValueConst array, std::uint32_t index, Value value) {
    if (JS_DefinePropertyValueUint32(ctx, array, index, value.take(),
                                     JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

JSValue jsCtxPatchLookup(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.patch.lookup: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.patch.lookup(script, pos): script 必须是非空字符串");
        }
        std::string script;
        if (!readPatchScriptArg(ctx, argv[0], &script)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.patch.lookup(script, pos): script 必须是非空字符串");
        }
        std::uint32_t pos = 0;
        if (!readPatchU32Arg(ctx, argv[1], &pos)) {
            return JS_ThrowTypeError(ctx,
                                     "ctx.patch.lookup: pos 必须是 0..0xFFFFFFFF 的整数");
        }
        lift::PatchLookup hit;
        bool found = false;
        {
            HostPause pause(impl);
            found = host->patchLookup(script, pos, &hit);
        }
        if (!found) return JS_UNDEFINED;
        Value out = qjs::newObject(ctx);
        if (out.isException()) return out.take();
        bool ok = defineReadOnly(ctx, out.raw(), "groupId", qjs::newInt64(ctx, hit.group_id));
        if (ok) ok = defineReadOnly(ctx, out.raw(), "page", qjs::newInt64(ctx, hit.page));
        if (!ok) return JS_EXCEPTION;
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.patch.lookup: 宿主异常（C++ exception at script boundary）");
    }
}

// 一个颜色设置 → `{kind:"literal",value}` / `{kind:"global",globalInt}`（v3；只读对象）。
Value makePatchColorObject(JSContext* ctx, const lift::PatchColor& color) {
    Value out = qjs::newObject(ctx);
    if (out.isException()) return out;
    const bool literal = color.kind == lift::PatchColor::Kind::Literal;
    bool ok = defineReadOnly(ctx, out.raw(), "kind", qjs::newString(ctx, literal ? "literal" : "global"));
    if (ok) {
        ok = literal
                 ? defineReadOnly(ctx, out.raw(), "value", qjs::newInt64(ctx, color.value))
                 : defineReadOnly(ctx, out.raw(), "globalInt", qjs::newInt64(ctx, color.global_int));
    }
    if (!ok) return Value(ctx, JS_EXCEPTION);
    return out;
}

// 一份字体元数据 → `{fontSize, rubySize, mainColor, subColor}`（v3；只读对象）。
Value makePatchFontObject(JSContext* ctx, const lift::PatchFont& font) {
    Value main = makePatchColorObject(ctx, font.main_color);
    if (main.isException()) return main;
    Value sub = makePatchColorObject(ctx, font.sub_color);
    if (sub.isException()) return sub;
    Value out = qjs::newObject(ctx);
    if (out.isException()) return out;
    const bool ok = defineReadOnly(ctx, out.raw(), "fontSize", qjs::newInt64(ctx, font.font_size)) &&
                    defineReadOnly(ctx, out.raw(), "rubySize", qjs::newInt64(ctx, font.ruby_size)) &&
                    defineReadOnly(ctx, out.raw(), "mainColor", std::move(main)) &&
                    defineReadOnly(ctx, out.raw(), "subColor", std::move(sub));
    if (!ok) return Value(ctx, JS_EXCEPTION);
    return out;
}

JSValue jsCtxPatchGroup(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.patch.group: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        if (argc < 2 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.patch.group(script, id): script 必须是非空字符串");
        }
        std::string script;
        if (!readPatchScriptArg(ctx, argv[0], &script)) {
            return JS_ThrowTypeError(ctx, "ctx.patch.group(script, id): script 必须是非空字符串");
        }
        std::uint32_t id = 0;
        if (!readPatchU32Arg(ctx, argv[1], &id)) {
            return JS_ThrowTypeError(ctx, "ctx.patch.group: id 必须是 0..0xFFFFFFFF 的整数");
        }
        lift::PatchGroup page;
        bool found = false;
        {
            HostPause pause(impl);
            found = host->patchGroup(script, id, &page);
        }
        if (!found) return JS_UNDEFINED;

        Value out = qjs::newObject(ctx);
        if (out.isException()) return out.take();
        bool ok = defineReadOnly(ctx, out.raw(), "id", qjs::newInt64(ctx, page.id));
        Value japanese(ctx, JS_NewArray(ctx));
        Value furigana(ctx, JS_NewArray(ctx));
        Value tokens(ctx, JS_NewArray(ctx));
        Value sites(ctx, JS_NewArray(ctx));
        ok = ok && !japanese.isException() && !furigana.isException() && !tokens.isException() &&
             !sites.isException();
        if (ok) {
            for (std::size_t i = 0; i < page.japanese.size(); ++i) {
                if (!appendArrayValue(ctx, japanese.raw(), static_cast<std::uint32_t>(i),
                                      qjs::newString(ctx, page.japanese[i]))) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok) {
            for (std::size_t i = 0; i < page.furigana.size(); ++i) {
                const auto& pair = page.furigana[i];
                Value item(ctx, JS_NewArray(ctx));
                if (item.isException()) {
                    ok = false;
                    break;
                }
                if (!appendArrayValue(ctx, item.raw(), 0, qjs::newString(ctx, pair.first)) ||
                    !appendArrayValue(ctx, item.raw(), 1, qjs::newString(ctx, pair.second)) ||
                    !appendArrayValue(ctx, furigana.raw(), static_cast<std::uint32_t>(i),
                                      std::move(item))) {
                    ok = false;
                    break;
                }
            }
        }
        // ★ v2 主字段：按基线页内行序的 `{kind:"text",text}` / `{kind:"ruby",word,reading}`。
        //   插件照序追加即可拼回日文原文（⛔ 不要再 `japanese.join("")` —— 那会丢振り仮名主词）。
        if (ok) {
            for (std::size_t i = 0; i < page.tokens.size(); ++i) {
                const lift::PatchToken& token = page.tokens[i];
                Value item = qjs::newObject(ctx);
                if (item.isException()) {
                    ok = false;
                    break;
                }
                if (token.kind == lift::PatchToken::Kind::Text) {
                    ok = defineReadOnly(ctx, item.raw(), "kind", qjs::newString(ctx, "text")) &&
                         defineReadOnly(ctx, item.raw(), "text", qjs::newString(ctx, token.text));
                } else if (token.kind == lift::PatchToken::Kind::Ruby) {
                    ok = defineReadOnly(ctx, item.raw(), "kind", qjs::newString(ctx, "ruby")) &&
                         defineReadOnly(ctx, item.raw(), "word", qjs::newString(ctx, token.word)) &&
                         defineReadOnly(ctx, item.raw(), "reading", qjs::newString(ctx, token.reading));
                } else {
                    // v3：行封口（`end-text-line`）—— 只有 kind，没有字符字段。
                    ok = defineReadOnly(ctx, item.raw(), "kind", qjs::newString(ctx, "line"));
                }
                if (!ok) {
                    qjs::clearException(ctx);
                    break;
                }
                if (!appendArrayValue(ctx, tokens.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok) {
            for (std::size_t i = 0; i < page.sites.size(); ++i) {
                if (!appendArrayValue(ctx, sites.raw(), static_cast<std::uint32_t>(i),
                                      qjs::newInt64(ctx, page.sites[i]))) {
                    ok = false;
                    break;
                }
            }
        }
        // ★ v3：该页的字体元数据（字号 / 振り仮名字号 / 主色 / 副色）。颜色只给 raw / global 引用，
        //   运行期解析（字节序口径见 `tools/adv-overlay-index.mjs` 的 describe「颜色字节序」）。
        Value font = ok ? makePatchFontObject(ctx, page.font) : Value(ctx, JS_EXCEPTION);
        if (font.isException()) {
            qjs::clearException(ctx);
            return JS_EXCEPTION;
        }
        if (ok) ok = defineReadOnly(ctx, out.raw(), "japanese", std::move(japanese));
        if (ok) ok = defineReadOnly(ctx, out.raw(), "furigana", std::move(furigana));
        if (ok) ok = defineReadOnly(ctx, out.raw(), "tokens", std::move(tokens));
        if (ok) ok = defineReadOnly(ctx, out.raw(), "font", std::move(font));
        if (ok) ok = defineReadOnly(ctx, out.raw(), "sites", std::move(sites));
        if (!ok) {
            qjs::clearException(ctx);
            return JS_EXCEPTION;
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.patch.group: 宿主异常（C++ exception at script boundary）");
    }
}

// `ctx.patch.layout()`：manifest 的可选 `advLayout`（ADV 文本层几何 + 默认层规则）。
//
// 形状：`{ rule?: {globalInt, equals, whenTrue, whenFalse},
//          layers: [{layer, x, y, w, h, originX, originY, alignMode, alignBase,
//                    textRight?, textBottom?}] }`
// ★ `textRight` / `textBottom` = `0x1c1` 的宽 / 高拷贝（文本区；层内、未缩放）。**只在索引里有这个键时
//   才出现**（该层没被 `0x1c1` 写过 ⇒ 属性不存在，消费方退回 `w` / `h`；⛔ 不在这里补 0）。
// 没有该字段 / 索引不可用 ⇒ `undefined`（⛔ 不编几何）。只读 manifest，不触发懒加载。
JSValue jsCtxPatchLayout(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        lift::ui::PluginCallHost* host = callHost(ctx);
        Impl* impl = implOf(ctx);
        if (!runSideAllowed(impl, host)) {
            return JS_ThrowTypeError(
                ctx, "ctx.patch.layout: 不在 Run 侧入口（Run 回调 / task continuation / 泵）里");
        }
        lift::PatchAdvLayout layout;
        bool found = false;
        {
            HostPause pause(impl);
            found = host->patchAdvLayout(&layout);
        }
        if (!found) return JS_UNDEFINED;

        Value out = qjs::newObject(ctx);
        if (out.isException()) return out.take();
        bool ok = true;
        if (layout.has_rule) {
            Value rule = qjs::newObject(ctx);
            if (rule.isException()) return rule.take();
            ok = defineReadOnly(ctx, rule.raw(), "globalInt", qjs::newInt64(ctx, layout.global_int)) &&
                 defineReadOnly(ctx, rule.raw(), "equals", qjs::newInt64(ctx, layout.equals)) &&
                 defineReadOnly(ctx, rule.raw(), "whenTrue", qjs::newInt64(ctx, layout.when_true)) &&
                 defineReadOnly(ctx, rule.raw(), "whenFalse", qjs::newInt64(ctx, layout.when_false));
            if (ok) ok = defineReadOnly(ctx, out.raw(), "rule", std::move(rule));
        }
        Value layers(ctx, JS_NewArray(ctx));
        if (layers.isException()) return layers.take();
        for (std::size_t i = 0; ok && i < layout.layers.size(); ++i) {
            const lift::PatchAdvLayer& src = layout.layers[i];
            Value item = qjs::newObject(ctx);
            if (item.isException()) {
                ok = false;
                break;
            }
            ok = defineReadOnly(ctx, item.raw(), "layer", qjs::newInt64(ctx, src.layer)) &&
                 defineReadOnly(ctx, item.raw(), "x", qjs::newInt64(ctx, src.x)) &&
                 defineReadOnly(ctx, item.raw(), "y", qjs::newInt64(ctx, src.y)) &&
                 defineReadOnly(ctx, item.raw(), "w", qjs::newInt64(ctx, src.w)) &&
                 defineReadOnly(ctx, item.raw(), "h", qjs::newInt64(ctx, src.h)) &&
                 defineReadOnly(ctx, item.raw(), "originX", qjs::newInt64(ctx, src.origin_x)) &&
                 defineReadOnly(ctx, item.raw(), "originY", qjs::newInt64(ctx, src.origin_y)) &&
                 defineReadOnly(ctx, item.raw(), "alignMode", qjs::newInt64(ctx, src.align_mode)) &&
                 defineReadOnly(ctx, item.raw(), "alignBase", qjs::newInt64(ctx, src.align_base));
            // ★ 可选：`0x1c1` 的宽 / 高拷贝只在该层写过时出现（⛔ 不补 0 —— 0 是个合法宽度，
            //   补了就会把"没写"变成"右界 0"，插件的折行会当场退化成每字一行）。
            if (ok && src.has_text_right) {
                ok = defineReadOnly(ctx, item.raw(), "textRight", qjs::newInt64(ctx, src.text_right));
            }
            if (ok && src.has_text_bottom) {
                ok = defineReadOnly(ctx, item.raw(), "textBottom", qjs::newInt64(ctx, src.text_bottom));
            }
            if (!ok) {
                qjs::clearException(ctx);
                break;
            }
            if (!appendArrayValue(ctx, layers.raw(), static_cast<std::uint32_t>(i), std::move(item))) {
                ok = false;
                break;
            }
        }
        if (ok) ok = defineReadOnly(ctx, out.raw(), "layers", std::move(layers));
        if (!ok) {
            qjs::clearException(ctx);
            return JS_EXCEPTION;
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.patch.layout: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// `ctx.config`（2026-11-25）：域式 JSON 配置（`<--appdata>/plugin-config.json`）
//
// 合同：`docs/03-emulator/plugin-runtime.md` §4.5 / §4.6 / §6 行 41–42；值类型与上限在
//       `runtime/config.h`（语言无关），宿主实现 = `src/plugin/plugin_config.cpp`（PIMPL）。
//
// ★ `ctx.config` 的宿主实现只有一份：RunCtx（Run 侧入口 = `runSideAllowed`）与两条渲染面
//   （`host.config` / `RenderCtx.config`，`__render` + current/builder）的门都在 `configCall`。
//   render 可经宿主桥写 `plugin-config.json`，仍⛔ 不做 guest 写 / 任意路径 I/O
//   （`ctx.appdata` 仍只 RunCtx）。
// ★ 为什么值走**中立树**而不是 JSON 字符串：沙箱里没有 `JSON`（`JS_NewContextRaw` + BaseObjects），
//   而且"原生 JS 值"是 d.ts 的合同；转换只在这里（nlohmann 在 plugin_config.cpp 的 PIMPL 里）。
// ★ 每个宿主调用都包 `HostPause`（同 `ctx.appdata.stat`）：宿主段不计用户 2 ms。
// =======================================================================================

// `ConfigValue` → JS 原生值（对象成员用 **DefineProperty** 装：`__proto__` 只当普通数据键，
// ⛔ 不走 `[[Set]]` 的原型 setter）。★ `depth` 是**防御性护栏**：`attach` 已按同一上限拒绝深层
// 文件；这里再挡一次，⛔ 不让宿主递归爆栈（B1）。
Value configValueToJs(JSContext* ctx, const lift::plugin::ConfigValue& value, std::size_t depth = 1) {
    using lift::plugin::ConfigValueKind;
    if (depth > lift::plugin::kConfigMaxDepth) {
        JS_ThrowInternalError(ctx, "ctx.config: 值嵌套超过上限（%zu 层）",
                              lift::plugin::kConfigMaxDepth);
        return Value::exception(ctx);
    }
    switch (value.kind) {
        case ConfigValueKind::Null:
            return Value::null(ctx);
        case ConfigValueKind::Bool:
            return qjs::newBool(ctx, value.boolean);
        case ConfigValueKind::Number:
            return qjs::newDouble(ctx, value.number);
        case ConfigValueKind::String:
            return qjs::newString(ctx, value.text);
        case ConfigValueKind::Array: {
            Value out(ctx, JS_NewArray(ctx));
            if (out.isException()) return out;
            for (std::size_t i = 0; i < value.items.size(); ++i) {
                Value item = configValueToJs(ctx, value.items[i], depth + 1);
                if (item.isException()) return item;
                // ★ 快照 = **普通可写对象**（`all()` 的深拷贝；改它不影响 store，但也不是冻结值）。
                if (JS_DefinePropertyValueUint32(
                        ctx, out.raw(), static_cast<std::uint32_t>(i), item.take(),
                        JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
                    qjs::clearException(ctx);
                    return Value::exception(ctx);
                }
            }
            return out;
        }
        case ConfigValueKind::Object: {
            Value out = qjs::newObject(ctx);
            if (out.isException()) return out;
            for (const auto& member : value.members) {
                Value item = configValueToJs(ctx, member.second, depth + 1);
                if (item.isException()) return item;
                if (JS_DefinePropertyValueStr(
                        ctx, out.raw(), member.first.c_str(), item.take(),
                        JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
                    qjs::clearException(ctx);
                    return Value::exception(ctx);
                }
            }
            return out;
        }
    }
    return Value::null(ctx);
}

// JS 原生值 → `ConfigValue`。false ⇒ `*why` 是原因（调用方转 TypeError）。
// ★ 只收 d.ts 的六种；`undefined` / 函数 / symbol / bigint 一律**响亮拒绝**（⛔ 不静默丢）。
// ★ `pause`（可空）：枚举 / 建树是**宿主 CPU** ⇒ pause；`JS_GetProperty*` 可能执行用户 getter
//   ⇒ 那几处 `stop()`，让 getter 的 CPU 仍算用户时间（I3）。
// ★ `depth` 从 1（根值）起，节点深度 > `kConfigMaxDepth` ⇒ 拒绝（与 `PluginConfig::set` 的
//   `validateValue` 同一句话；⛔ 不要一边 `>` 一边 `>=`）。
bool jsToConfigValue(JSContext* ctx, JSValueConst value, std::size_t depth, std::size_t* nodes,
                     HostPause* pause, lift::plugin::ConfigValue* out, std::string* why) {
    if (depth > lift::plugin::kConfigMaxDepth) {
        *why = "值嵌套太深（上限 " + std::to_string(lift::plugin::kConfigMaxDepth) + " 层）";
        return false;
    }
    if (++(*nodes) > lift::plugin::kConfigMaxNodes) {
        *why = "值太大（节点上限 " + std::to_string(lift::plugin::kConfigMaxNodes) + "）";
        return false;
    }
    if (JS_IsNull(value)) {
        *out = lift::plugin::ConfigValue::null();
        return true;
    }
    if (JS_IsBool(value)) {
        bool b = false;
        if (!qjs::toBool(ctx, value, &b)) {
            qjs::clearException(ctx);
            *why = "布尔值读取失败";
            return false;
        }
        *out = lift::plugin::ConfigValue::fromBool(b);
        return true;
    }
    if (JS_IsNumber(value)) {
        double d = 0.0;
        if (!qjs::toDouble(ctx, value, &d)) {
            qjs::clearException(ctx);
            *why = "数字读取失败";
            return false;
        }
        if (!std::isfinite(d)) {
            *why = "数字必须是有限的（NaN / Infinity 不支持）";
            return false;
        }
        *out = lift::plugin::ConfigValue::fromNumber(d);
        return true;
    }
    if (JS_IsString(value)) {
        std::string text;
        if (!qjs::toString(ctx, value, &text)) {
            qjs::clearException(ctx);
            *why = "字符串读取失败";
            return false;
        }
        *out = lift::plugin::ConfigValue::fromString(std::move(text));
        return true;
    }
    if (JS_IsFunction(ctx, value)) {
        *why = "值不能是函数";
        return false;
    }
    if (JS_IsArray(value)) {
        Value length = qjs::getProperty(ctx, value, "length");
        std::uint32_t count = 0;
        if (length.isException() || !length.isNumber() ||
            !qjs::toUint32(ctx, length.raw(), &count)) {
            qjs::clearException(ctx);
            *why = "数组长度读取失败";
            return false;
        }
        lift::plugin::ConfigValue arr = lift::plugin::ConfigValue::array();
        for (std::uint32_t i = 0; i < count; ++i) {
            // ★ 元素读可能触发 getter / 访问器 ⇒ 这段算**用户 JS**。
            if (pause != nullptr) pause->stop();
            Value item(ctx, JS_GetPropertyUint32(ctx, value, i));
            if (pause != nullptr) pause->resume();
            if (item.isException()) {
                qjs::clearException(ctx);
                *why = "数组元素读取失败";
                return false;
            }
            lift::plugin::ConfigValue child;
            if (!jsToConfigValue(ctx, item.raw(), depth + 1, nodes, pause, &child, why)) return false;
            arr.items.push_back(std::move(child));
        }
        *out = std::move(arr);
        return true;
    }
    if (JS_IsObject(value)) {
        JSPropertyEnum* table = nullptr;
        std::uint32_t count = 0;
        if (JS_GetOwnPropertyNames(ctx, &table, &count, value,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            qjs::clearException(ctx);
            *why = "对象属性读取失败";
            return false;
        }
        lift::plugin::ConfigValue object = lift::plugin::ConfigValue::object();
        bool ok = true;
        for (std::uint32_t i = 0; i < count; ++i) {
            const char* raw_key = JS_AtomToCString(ctx, table[i].atom);
            if (raw_key == nullptr) {
                qjs::clearException(ctx);
                *why = "对象 key 读取失败";
                ok = false;
                break;
            }
            std::string key(raw_key);
            JS_FreeCString(ctx, raw_key);
            // ★ 同数组：属性值读可能跑用户 getter。
            if (pause != nullptr) pause->stop();
            Value item(ctx, JS_GetPropertyStr(ctx, value, key.c_str()));
            if (pause != nullptr) pause->resume();
            if (item.isException()) {
                qjs::clearException(ctx);
                *why = "对象属性读取失败";
                ok = false;
                break;
            }
            lift::plugin::ConfigValue child;
            if (!jsToConfigValue(ctx, item.raw(), depth + 1, nodes, pause, &child, why)) {
                ok = false;
                break;
            }
            object.members.emplace_back(std::move(key), std::move(child));
        }
        JS_FreePropertyEnum(ctx, table, count);
        if (!ok) return false;
        *out = std::move(object);
        return true;
    }
    *why = "值只能是 null / bool / 有限数字 / 字符串 / 数组 / 对象";
    return false;
}

// 抛一个**真正的 `Error`**（`ctx.config.domain()` 在 `available=false` 时是 `Error("no_appdata")`，
// ⛔ 不是 TypeError —— d.ts / 文档的口径就是这一句）。构造失败时退回 InternalError（仍是 throw）。
JSValue throwPlainError(JSContext* ctx, const std::string& message) {
    Value global = qjs::getGlobalObject(ctx);
    if (global.isException()) {
        qjs::clearException(ctx);
        return JS_ThrowInternalError(ctx, "%s", message.c_str());
    }
    Value ctor = qjs::getProperty(ctx, global.raw(), "Error");
    Value text = qjs::newString(ctx, message);
    if (ctor.isException() || text.isException() || !ctor.isFunction()) {
        qjs::clearException(ctx);
        return JS_ThrowInternalError(ctx, "%s", message.c_str());
    }
    JSValueConst argv[1] = {text.raw()};
    Value error(ctx, JS_Call(ctx, ctor.raw(), JS_UNDEFINED, 1, argv));
    if (error.isException()) {
        qjs::clearException(ctx);
        return JS_ThrowInternalError(ctx, "%s", message.c_str());
    }
    return JS_Throw(ctx, error.take());
}

// `domain` 对象把域 id 藏在**不可枚举**的 `__domain` 属性里（每次 `domain(id)` 新建一个对象；
// 同一个 store 共享）。⛔ 不用 `JS_NewCFunctionData`：它没有公开的 data 读口。
constexpr const char* kConfigDomainProp = "__domain";
// ★ D2：渲染面的不可枚举标记（RunCtx 的对象**没有**它）。经典 `host.config` 与
//   `RenderCtx.config` 的 config / domain 对象都带 `__render` ⇒ trampoline 走"正在 render"那条门；
//   RunCtx 的走 `runSideAllowed`（Run 回调 / task continuation / 泵；render 里 false）。
//   ⛔ 不做帧令牌：经典 `host` 是**全局对象**（跨帧合法），而 `__render` 挡的是"把对象存下来、
//   离开 render 再调"（两条渲染面同一口径）。
constexpr const char* kConfigRenderProp = "__render";

// 在 config / domain 对象上装渲染标记（不可枚举、不可写、不可配置）。
bool markConfigObject(JSContext* ctx, JSValueConst obj, bool render) {
    if (!render) return true;
    if (JS_DefinePropertyValueStr(ctx, obj, kConfigRenderProp, JS_NewBool(ctx, true), 0) < 0) {
        qjs::clearException(ctx);
        return false;
    }
    return true;
}

// 本调用的桥：render 面（经典 `host.config`）= `UiHostOps::config`；RunCtx = `PluginCallHost::config()`。
// ★ 两个面都**只**经这一个函数取桥 ⇒ ⛔ 不出现第二份"从哪拿 config"的分支。
lift::plugin::ConfigBridge* configBridgeFor(const Impl& impl, bool render) {
    if (render) {
        return impl.current != nullptr && impl.current->host != nullptr ? impl.current->host->config
                                                                       : nullptr;
    }
    return impl.call_host != nullptr ? impl.call_host->config() : nullptr;
}

// 本调用的桥 + **门**（一份实现体，两条门）：
//   · render 面（对象带 `__render`）：必须正在 render（`current` / `builder` 非空）；
//   · Run 面（无标记）：必须正在 **Run 侧入口**（`runSideAllowed`：Run 回调 / task continuation /
//     泵）—— 存下来的 RunCtx 在 render 里调用（`in_run_entry == false`）、或存下来的 `host.config`
//     domain 在回调外调用，都走这条 ⇒ TypeError。
// 返回 nullptr ⇒ `*why` 是原因（调用方转 TypeError）。
lift::plugin::ConfigBridge* configCall(JSContext* ctx, JSValueConst this_val, std::string* why,
                                       bool* render_face) {
    if (render_face != nullptr) *render_face = false;
    Impl* impl = implOf(ctx);
    if (impl == nullptr) {
        *why = "脚本引擎上下文不可用";
        return nullptr;
    }
    bool render_marked = false;
    if (JS_IsObject(this_val)) {
        Value flag = qjs::getProperty(ctx, this_val, kConfigRenderProp);
        if (flag.isException()) {
            qjs::clearException(ctx);
        } else if (!flag.isUndefined()) {
            render_marked = true;
        }
    }
    if (render_marked) {
        if (impl->current == nullptr || impl->builder == nullptr) {
            *why = "只能在 render() 内调用（这个对象是渲染面的）";
            return nullptr;
        }
        lift::plugin::ConfigBridge* bridge = configBridgeFor(*impl, /*render=*/true);
        if (bridge == nullptr) {
            *why = "宿主没有接 config 桥（渲染面需要 UiHostOps::config）";
            return nullptr;
        }
        if (render_face != nullptr) *render_face = true;
        return bridge;
    }
    lift::ui::PluginCallHost* host = impl->call_host;
    // ★ P0：Run 面的门 = **Run 侧入口**（Run 回调 / task continuation / 泵）；render 里打开的是
    //   "存下来的 RunCtx 的 config" ⇒ `in_run_entry == false` ⇒ TypeError（渲染面走上面的分支）。
    if (!runSideAllowed(impl, host)) {
        *why = "不在 Run 侧入口（Run 回调 / task continuation / 泵）里";
        return nullptr;
    }
    lift::plugin::ConfigBridge* bridge = host->config();
    if (bridge == nullptr) {
        *why = "宿主没有接 config 桥（PluginCallHost::config 返回 nullptr）";
        return nullptr;
    }
    return bridge;
}

JSValue makeConfigDomain(JSContext* ctx, const std::string& domain, bool render) {
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj.take();
    bool ok = setFunction(ctx, obj.raw(), "get", jsCtxConfigGet, 2, nullptr) &&
              setFunction(ctx, obj.raw(), "has", jsCtxConfigHas, 1, nullptr) &&
              setFunction(ctx, obj.raw(), "set", jsCtxConfigSet, 2, nullptr) &&
              setFunction(ctx, obj.raw(), "delete", jsCtxConfigDelete, 1, nullptr) &&
              setFunction(ctx, obj.raw(), "all", jsCtxConfigAll, 0, nullptr);
    if (ok) {
        Value id = qjs::newString(ctx, domain);
        ok = !id.isException() &&
             JS_DefinePropertyValueStr(ctx, obj.raw(), kConfigDomainProp, id.take(), 0) >= 0;
        if (!ok) qjs::clearException(ctx);
    } else {
        qjs::clearException(ctx);
    }
    if (ok) ok = markConfigObject(ctx, obj.raw(), render);
    if (!ok) return JS_EXCEPTION;
    return obj.take();
}

// `render=false` ⇒ RunCtx 的 `ctx.config`；`render=true` ⇒ 经典回退 HUD 的 `host.config`
// **与** `RenderCtx.config`（★ 2026-11-26：两条渲染面共用这一份，⛔ 不复制第二套）。
Value makeConfigObject(Impl& impl, bool render) {
    JSContext* ctx = impl.ctx;
    Value obj = qjs::newObject(ctx);
    if (obj.isException()) return obj;
    lift::plugin::ConfigBridge* bridge = configBridgeFor(impl, render);
    const bool available = bridge != nullptr && bridge->available();
    bool ok = defineReadOnly(ctx, obj.raw(), "available", qjs::newBool(ctx, available));
    if (ok) ok = setFunction(ctx, obj.raw(), "domain", jsCtxConfigDomain, 1, nullptr);
    if (ok) ok = markConfigObject(ctx, obj.raw(), render);
    if (!ok) return Value::exception(ctx);
    return obj;
}

// 经典回退 HUD 的 `host.config`（D2）：**getter**，每次访问按"这一帧有没有桥"现算。
// ★ 没有桥 / 不在 render ⇒ `undefined`（⛔ 不抛：HUD 每帧都要读，optional 能力不能把叠层打黑）。
// ★ 与 `RenderCtx.config` 的区别只在**缺桥时**：`RenderCtx.config` 恒是一个对象
//   （`available=false`），因为它是 d.ts 的成员、HUD 要能区分"成员缺失"与"接桥但没 appdata"。
JSValue jsHostConfig(JSContext* ctx, JSValueConst /*this_val*/, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        Impl* impl = implOf(ctx);
        if (impl == nullptr || impl->current == nullptr) return JS_UNDEFINED;
        lift::plugin::ConfigBridge* bridge = configBridgeFor(*impl, /*render=*/true);
        if (bridge == nullptr) return JS_UNDEFINED;
        Value config = makeConfigObject(*impl, /*render=*/true);
        if (config.isException()) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "host.config: 分配结果对象失败");
        }
        return config.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "host.config: 宿主异常（C++ exception at script boundary）");
    }
}

// `this` 必须是 `domain(id)` 返回的那个对象（方法被摘下来单独调用 ⇒ TypeError，⛔ 不猜域）。
bool configDomainOf(JSContext* ctx, JSValueConst this_val, std::string* domain, std::string* why) {
    if (!JS_IsObject(this_val)) {
        *why = "必须作为 domain 对象的方法调用";
        return false;
    }
    Value v = qjs::getProperty(ctx, this_val, kConfigDomainProp);
    if (v.isException() || !v.isString() || !qjs::toString(ctx, v.raw(), domain)) {
        qjs::clearException(ctx);
        *why = "必须作为 domain 对象的方法调用";
        return false;
    }
    return true;
}

JSValue jsCtxConfigDomain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        if (!JS_IsObject(this_val)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain: 必须作为 ctx.config 的方法调用");
        }
        std::string why;
        bool render_face = false;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, &render_face);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain: %s", why.c_str());
        }
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(id): id 必须是字符串");
        }
        std::string id;
        if (!qjs::toString(ctx, argv[0], &id)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.config.domain: id 读取失败");
        }
        // ★ 没有 --appdata ⇒ `Error("no_appdata")`（⛔ 不降级成内存态）。
        if (!bridge->available()) return throwPlainError(ctx, "no_appdata");
        {
            HostPause pause(implOf(ctx));
            if (!bridge->checkDomain(id, &why)) {
                return JS_ThrowTypeError(ctx, "ctx.config.domain('%s'): %s", id.c_str(), why.c_str());
            }
        }
        return makeConfigDomain(ctx, id, render_face);
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxConfigGet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        std::string why;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, nullptr);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).get: %s", why.c_str());
        }
        std::string domain;
        if (!configDomainOf(ctx, this_val, &domain, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).get: %s", why.c_str());
        }
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').get(key): key 必须是字符串",
                                     domain.c_str());
        }
        std::string key;
        if (!qjs::toString(ctx, argv[0], &key)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').get: key 读取失败",
                                     domain.c_str());
        }
        lift::plugin::ConfigValue value;
        bool found = false;
        bool ok = true;
        // ★ HostPause 罩住**整段**：store 调用 + `ConfigValue → JS` 的建树（纯宿主 CPU）。
        Value out = Value::undefined(ctx);
        {
            HostPause pause(implOf(ctx));
            ok = bridge->get(domain, key, &value, &found, &why);
            if (ok && found) out = configValueToJs(ctx, value);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').get('%s'): %s", domain.c_str(),
                                     key.c_str(), why.c_str());
        }
        if (!found) return argc >= 2 ? JS_DupValue(ctx, argv[1]) : JS_UNDEFINED;
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain(...).get: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxConfigHas(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        std::string why;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, nullptr);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).has: %s", why.c_str());
        }
        std::string domain;
        if (!configDomainOf(ctx, this_val, &domain, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).has: %s", why.c_str());
        }
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').has(key): key 必须是字符串",
                                     domain.c_str());
        }
        std::string key;
        if (!qjs::toString(ctx, argv[0], &key)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').has: key 读取失败",
                                     domain.c_str());
        }
        bool found = false;
        bool ok = true;
        {
            HostPause pause(implOf(ctx));
            ok = bridge->has(domain, key, &found, &why);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').has('%s'): %s", domain.c_str(),
                                     key.c_str(), why.c_str());
        }
        return JS_NewBool(ctx, found);
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain(...).has: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxConfigSet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        std::string why;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, nullptr);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).set: %s", why.c_str());
        }
        std::string domain;
        if (!configDomainOf(ctx, this_val, &domain, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).set: %s", why.c_str());
        }
        if (argc < 2) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').set(key, value)", domain.c_str());
        }
        if (!JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').set(key, value): key 必须是字符串",
                                     domain.c_str());
        }
        std::string key;
        if (!qjs::toString(ctx, argv[0], &key)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').set: key 读取失败",
                                     domain.c_str());
        }
        lift::plugin::ConfigValue value;
        std::size_t nodes = 0;
        // ★ 从**这里**到 `configSet` 返回都在同一个 HostPause 里：枚举/建树是宿主 CPU；
        //   `jsToConfigValue` 会在 `JS_GetProperty*` 前后 stop/resume（getter 仍算用户时间）。
        HostPause pause(implOf(ctx));
        if (!jsToConfigValue(ctx, argv[1], 1, &nodes, &pause, &value, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').set('%s'): %s", domain.c_str(),
                                     key.c_str(), why.c_str());
        }
        lift::plugin::ConfigReceipt receipt;
        const bool ok = bridge->set(domain, key, value, &receipt, &why);
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').set('%s'): %s", domain.c_str(),
                                     key.c_str(), why.c_str());
        }
        Value out = qjs::newObject(ctx);
        if (out.isException()) return out.take();
        bool wrote = defineReadOnly(ctx, out.raw(), "applied", qjs::newBool(ctx, receipt.applied));
        if (wrote && receipt.code != nullptr && receipt.code[0] != '\0') {
            wrote = defineReadOnly(ctx, out.raw(), "code", qjs::newString(ctx, receipt.code));
        }
        if (!wrote) {
            qjs::clearException(ctx);
            return JS_EXCEPTION;
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain(...).set: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxConfigDelete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    try {
        std::string why;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, nullptr);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).delete: %s", why.c_str());
        }
        std::string domain;
        if (!configDomainOf(ctx, this_val, &domain, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).delete: %s", why.c_str());
        }
        if (argc < 1 || !JS_IsString(argv[0])) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').delete(key): key 必须是字符串",
                                     domain.c_str());
        }
        std::string key;
        if (!qjs::toString(ctx, argv[0], &key)) {
            qjs::clearException(ctx);
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').delete: key 读取失败",
                                     domain.c_str());
        }
        bool removed = false;
        bool ok = true;
        {
            HostPause pause(implOf(ctx));
            ok = bridge->erase(domain, key, &removed, &why);
        }
        if (!ok) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain('%s').delete('%s'): %s",
                                     domain.c_str(), key.c_str(), why.c_str());
        }
        return JS_NewBool(ctx, removed);
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain(...).delete: 宿主异常（C++ exception at script boundary）");
    }
}

JSValue jsCtxConfigAll(JSContext* ctx, JSValueConst this_val, int /*argc*/, JSValueConst* /*argv*/) {
    try {
        std::string why;
        lift::plugin::ConfigBridge* bridge = configCall(ctx, this_val, &why, nullptr);
        if (bridge == nullptr) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).all: %s", why.c_str());
        }
        std::string domain;
        if (!configDomainOf(ctx, this_val, &domain, &why)) {
            return JS_ThrowTypeError(ctx, "ctx.config.domain(...).all: %s", why.c_str());
        }
        lift::plugin::ConfigValue value;
        Value out = Value::undefined(ctx);
        {
            // ★ 整段（store + 建树）都在 HostPause 里；大域的 `all()` 不许被记成用户 2 ms。
            HostPause pause(implOf(ctx));
            value = bridge->all(domain);
            out = configValueToJs(ctx, value);
        }
        return out.take();
    } catch (...) {
        return JS_ThrowTypeError(ctx, "ctx.config.domain(...).all: 宿主异常（C++ exception at script boundary）");
    }
}

// =======================================================================================
// `PluginScript` 的实现
// =======================================================================================
class QuickJsPluginScript final : public PluginScript {
public:
    explicit QuickJsPluginScript(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
    ~QuickJsPluginScript() override {
        if (impl_) impl_->shutdown();
    }

    bool hasRender() const override {
        for (const Impl::PluginRegistration& reg : impl_->plugins) {
            if (reg.has_render) return true;
        }
        return false;
    }
    bool hasStart() const override {
        for (const Impl::PluginRegistration& reg : impl_->plugins) {
            if (reg.has_start) return true;
        }
        return false;
    }

    std::vector<PluginFacet> facets() const override {
        std::vector<PluginFacet> out;
        if (impl_ == nullptr) return out;
        out.reserve(impl_->plugins.size());
        for (const Impl::PluginRegistration& reg : impl_->plugins) {
            // ★ **具名**初始化：`PluginFacet` 的 bool 字段相邻，位置初始化在加字段后会静默换位。
            const bool has_settings = reg.settings.has_value() && !reg.settings->domain.empty();
            out.push_back(PluginFacet{.name = reg.name,
                                      .has_start = reg.has_start,
                                      .has_render = reg.has_render,
                                      .builtin = reg.builtin,
                                      .has_settings = has_settings});
        }
        return out;
    }

    // ---- per-plugin profile（`--plugin-profile`）：只读账，⛔ 不在这里存第二份数字 ----
    bool profileEnabled() const override { return impl_ != nullptr && impl_->profile_on; }

    std::vector<PluginProfileRow> profileRows() const override {
        std::vector<PluginProfileRow> out;
        // ★ 关着时**没有账**（⛔ 不返回一片 0 冒充"已量"）。
        if (impl_ == nullptr || !impl_->profile_on) return out;
        out.reserve(impl_->plugins.size());
        for (std::size_t i = 0; i < impl_->plugins.size(); ++i) {
            const Impl::PluginRegistration& reg = impl_->plugins[i];
            // 结构不变量：开着时两个向量等长；万一不一致也只给"没有账"的行（⛔ 不猜 / 不补建）。
            const ProfileSlot empty{};
            const ProfileSlot& slot = i < impl_->profile_slots.size() ? impl_->profile_slots[i] : empty;
            out.push_back(PluginProfileRow{.index = i,
                                           .name = reg.name,
                                           .builtin = reg.builtin,
                                           .start = profileCountersOf(slot.start),
                                           .tick = profileCountersOf(slot.tick),
                                           .render = profileCountersOf(slot.render)});
        }
        return out;
    }

    // ★ 非拥有：指向 `impl_->plugins[index].settings`；`Impl::shutdown()` 清空后失效。
    const PluginSettingsSpec* settingsSpec(std::size_t index) const override {
        if (impl_ == nullptr || index >= impl_->plugins.size()) return nullptr;
        const std::optional<PluginSettingsSpec>& settings = impl_->plugins[index].settings;
        return settings.has_value() ? &*settings : nullptr;
    }

    bool startOne(PluginCallHost& host, const lift::plugin::Budget& budget, std::size_t index,
                  std::string* err) override {
        if (impl_ == nullptr || index >= impl_->plugins.size()) {
            if (err != nullptr) *err = "quickjs: 插件已 shutdown / 注册项不存在";
            return false;
        }
        const Impl::PluginRegistration& reg = impl_->plugins[index];
        if (!reg.has_start) return true;
        return call(host, reg.start, budget, reg.name, index, err);
    }

    const std::string& activeName() const override { return impl_->active_plugin; }

    bool overran() const override { return impl_->overran; }

    // ★ Run 存活 = 没有待推的异步工作（task / once / waitAny / delay / at 订阅）。
    bool hasPendingWork() const override {
        if (impl_ == nullptr) return false;
        return !impl_->tasks.empty() || !impl_->onces.empty() || !impl_->delays.empty() ||
               !impl_->wait_anys.empty() || !impl_->at_subs.empty();
    }

    // ★ S2b：非 tick 入口的泵（唯一实现 = `pumpImpl`；调用点 = `PluginHost::onReadPoint` /
    //   `renderFrame()` 开头）。`in_callback_` 保持 false，但 ★ P0 起泵是 Run 侧入口
    //   （`in_run_entry`）⇒ 里面的 continuation 可以 once/at/task/finish/…（见 `pumpImpl`）。
    void pump(PluginCallHost& host, const lift::plugin::Budget& budget) override {
        if (impl_ != nullptr) pumpImpl(*impl_, &host, budget);
    }

    // ★ P0：Run 收口 ⇒ 丢掉不再推进的 `ctx.delay`（不 resolve、也不再跑 JS）。
    //   `PluginHost::releaseRunHooks()` 是唯一调用点（fail / finish / quit / exit / runner done /
    //   budget 超限 / 卸载 / 析构都经它）⇒ 不新增"第二个收口点"。
    void onRunClosed() override {
        if (impl_ != nullptr && impl_->ctx != nullptr) {
            impl_->clearDelays();
            impl_->clearWaitAnys();
        }
    }

    void shutdown() override { impl_->shutdown(); }

    // ---- `UiScript`（C2b）：render = 调 JS `render(RenderCtx)`；没有 render ⇒ true + 空 list ----
    bool render(UiBuilder& builder, const UiFrameReadings& readings, std::string* err) override {
        return renderFrame(builder, readings, err);
    }
    // ★ D2：`ctx.config` 的写盘口 —— present_sdl 在**每帧 render 之后**调一次（与 Run 回调末的
    //   `PluginHost` flush 同一口径；⛔ 不进 2 ms 预算 —— 它不在 Run 回调里）。
    void flushConfig(std::string* warn) override {
        if (impl_ != nullptr && impl_->render_bridge != nullptr) {
            impl_->render_bridge->flushIfDirty(warn);
        }
    }
    // ★ D2 的生命周期：`PluginHost` 先于本脚本析构 ⇒ 宿主在桥失效前清缓存（见 `UiScript`）。
    void forgetConfigBridge() override {
        if (impl_ != nullptr) impl_->render_bridge = nullptr;
    }
    // `UiScript::setBudget` 来的是**绝对** deadline（steady_clock 纳秒；0 = 不限）⇒ 直接用，
    // ⛔ 不再加 `steadyNowNs()`（那是回调用**相对**预算的形状）。
    void setBudget(std::uint64_t deadline_ns, std::uint32_t op_limit) override {
        impl_->deadline_ns = deadline_ns;
        impl_->op_limit = op_limit;
    }
    void setCallHost(PluginCallHost* host) override { impl_->call_host_persistent = host; }
    // ★ C2b-2：`ctx.draw.text` / `ctx.draw.measure` 的宿主字体（非拥有）。装载时还不知道模块
    //   有没有 `render`（`PluginLoadOptions.font` 因此保留）；窗口装配在**得知有 render 之后**
    //   才接线，所以这条 late setter 必须与装载期那条写**同一个**字段（`Impl::font`）。
    void setFont(lift::FontEngine* font) override { impl_->font = font; }

private:
    bool renderFrame(UiBuilder& builder, const UiFrameReadings& readings, std::string* err) {
        Impl& impl = *impl_;
        if (impl.ctx == nullptr) {
            if (err != nullptr) *err = "quickjs: 插件已 shutdown";
            return false;
        }
        // ★ P0：**render 永不打开 Run 侧门** —— 存下来的 RunCtx 里的 fail / finish / quit / exit / profile /
        //   appdata / config / once / at / task / delay 一律 TypeError（既有守卫
        //   `plugin/render-stored-runctx-rejected`）。变异条目 `plugin-render-gate` 把下面这个
        //   `false` 改成 `true` ⇒ 那条守卫当场红。
        RunEntryScope render_entry(&impl, /*run=*/false);
        // ★ S2b-2（复审 S2-2）：Run 已到**终态**（failed / finished / quit / exit / runner failed）⇒
        //   与 `PluginHost::onReadPoint` 的早退**同口径**：不泵、不 settle、不跑用户 JS。
        //   Run 收口后窗口档每个 present 仍会调 render；继续 drain 用户 continuation 等于绕过
        //   "Run 已收口后不再跑用户 JS"这条不变量，配合 `settleTasks` 还能把 finished 翻成 failed。
        //   ⛔ 不用 `runner_.done()` 当判据：正常 done 的 Run 仍要画（与读点泵的门一致）。
        if (impl.call_host_persistent != nullptr && impl.call_host_persistent->runTerminal()) {
            impl.render_bridge = nullptr;  // 本轮没有 render ⇒ 不 flush 上一帧的桥
            return true;
        }
        // ★ S2b：**render 边界**的泵（没有第三个 pump 概念）。`call_host` 用 persistent 那份
        //   （render 自己的 Run 侧门是 **false**；泵在自己作用域里临时打开 ⇒ 泵的 continuation 可用
        //   注册 / 控制面，render 本体仍不可用 —— 嵌套的保存-恢复）。
        //   ★ 必须在 `setBudget` 之后调用（present_sdl 每帧先设本帧墙钟预算）——`pumpImpl`
        //   自己**保存-恢复** `deadline_ns`，所以本帧的 20 ms 不会被子泵的 CPU 窗冲掉。
        // ★ S2b-2（复审 S3）：`overran` 也要保存-恢复。本帧 render 的预算窗从 0 起（先清），泵之后
        //   单独保存它自己的读数 —— 否则下面那句 `impl.overran = false` 会把泵的超预算读数冲掉
        //   （与 `pumpImpl` 头注"留下读数"矛盾；`plugin/pump-budget` 走读点泵所以发现不了）。
        impl.overran = false;
        if (impl.call_host_persistent != nullptr) {
            pumpImpl(impl, impl.call_host_persistent, lift::plugin::Budget{});
        }
        const bool pump_overran = impl.overran;
        // ★ 这一帧没有桥 / 没有 render ⇒ flush 必须是 no-op（⛔ 不能拿上一帧的桥再 flush 一次）。
        impl.render_bridge = nullptr;
        // ★ 没有 `render` 的注册项**合法**（纯 Run / headless）：present_sdl 只在挂了 overlay 时调
        //   render ⇒ 这里必须干净地返回 true + 空 list（⛔ 不是失败、也不逼插件画东西）。
        // ★ 每个注册项**单独 catch**：一个坏 module 只跳过自己（log 一行），不杀宿主 / 其他插件。
        bool any_render = false;
        bool any_overran = false;
        // ★ 三个指针与 RunCtx 的注入同一套纪律：无论成败都复位（下一次 render 不能看到上一次的）。
        impl.builder = &builder;
        impl.current = &readings;
        // ★ render 里 `ctx.read` / `ctx.log` 也要有来路：宿主在 init 时设的**非拥有**指针在这里
        //   临时成为 `call_host`（回调外没有别的 ctx；回调期间由 `call()` 的形参覆盖）。
        impl.call_host = impl.call_host_persistent;
        // ★ D2：把本帧的 config 桥缓存到 `render_bridge`（flushConfig 在 render 返回之后还要用它
        //   —— 那时 current / call_host 已经复位）。消费者 = 经典 `host.config` **与**
        //   `RenderCtx.config`（两条渲染面同一份）。
        impl.render_bridge = configBridgeFor(impl, /*render=*/true);
        // ★ per-plugin profile：开关快照取在循环外（关着时每个注册项只多一次 bool 判断；
        //   `&reg - data()` 只在分支内算）。
        const bool profile = impl.profile_on;
        for (Impl::PluginRegistration& reg : impl.plugins) {
            if (!reg.has_render) continue;
            any_render = true;
            const std::string saved_active = impl.active_plugin;
            impl.active_plugin = reg.name;
            // ★ per-plugin profile 的归因键 = **本注册项下标**（与 `active_plugin` 同点保存-恢复；
            //   ⛔ 不按名字反查 —— 同名注册项合法）。
            const std::size_t saved_active_index = impl.active_plugin_index;
            const std::size_t reg_index = static_cast<std::size_t>(&reg - impl.plugins.data());
            impl.active_plugin_index = reg_index;
            // ★ 本帧 render 的预算窗从 0 起；`deadline_ns` 是 present_sdl 给的**整帧**墙钟。
            impl.ops = 0;
            impl.overran = false;
            impl.cpu_deadline_ns = 0;
            bool ok = true;
            bool js_called = false;
            std::string local_err;
            // per-plugin profile 的窗口：`buildRenderCtx` **之后**、`JS_Call` 之前开；
            //   本注册项**自己的** drain 之后关（§设计 §2.1）。
            std::uint64_t profile_start_ns = 0;
            std::uint64_t profile_gen = 0;
            try {
                Value ctx_obj;
                if (!buildRenderCtx(impl, &ctx_obj)) {
                    ok = false;
                    local_err = "组 RenderCtx 失败";
                } else {
                    JSValueConst argv[1] = {ctx_obj.raw()};
                    if (profile) {
                        profile_start_ns = lift::plugin::pluginNowNs();
                        profile_gen = impl.profile_generation;
                    }
                    js_called = true;
                    Value ret(impl.ctx, JS_Call(impl.ctx, reg.render.raw(), JS_UNDEFINED, 1, argv));
                    if (ret.isException()) {
                        qjs::takeException(impl.ctx, impl.origin, &local_err);
                        ok = false;
                    }
                }
            } catch (...) {
                ok = false;
                local_err = "宿主异常（C++ exception at script boundary）";
            }
            // ★ 同一墙钟预算窗内 drain（microtask 仍属于这个 render 的入口）。
            if (js_called) {
                std::string drain_err;
                if (!drainPendingJobs(impl, &drain_err) && ok) {
                    ok = false;
                    local_err = drain_err.empty() ? "microtask drain 失败" : drain_err;
                }
            }
            // ★ per-plugin profile 关窗：JS 本体 + **本注册项自己的** drain；抛错的 render 也照记
            //   （否则"每次都抛"的插件会显示 calls=0，被误读成"它很便宜"）。错误 `log` 在窗之外。
            if (profile && js_called) {
                const std::uint64_t profile_end_ns = lift::plugin::pluginNowNs();
                recordProfile(impl, reg_index, ProfileKind::Render, profile_gen,
                              profile_end_ns >= profile_start_ns ? profile_end_ns - profile_start_ns
                                                                 : 0);
            }
            // ★ 本帧 render 自己的 overrun 读数（逐注册项累计）。
            if (impl.overran) any_overran = true;
            if (!ok) {
                const std::string text = impl.origin + ": plugin '" + reg.name +
                                         "' 的 render 失败（已跳过这个插件）：" + local_err;
                if (impl.call_host_persistent != nullptr) {
                    impl.call_host_persistent->log("error", text);
                } else {
                    std::fprintf(stderr, "%s\n", text.c_str());
                }
            }
            impl.active_plugin = saved_active;
            impl.active_plugin_index = saved_active_index;
        }
        // ★ S2b：render 的 drain 也可能让 task 完成 / 拒绝 ⇒ **同一入口**检查 settle
        //   （在 `call_host` 复位之前）。task 拒绝按"运行期回调异常"口径 log + 忽略。
        if (impl.call_host != nullptr) settleTasks(impl, impl.call_host);
        impl.active_plugin.clear();
        impl.active_plugin_index = kNoPluginIndex;
        impl.builder = nullptr;
        impl.current = nullptr;
        impl.call_host = nullptr;
        impl.overran = any_overran || pump_overran;
        // ★ 任一 render 抛错 ⇒ 已 log + 跳过；宿主照常 present（⛔ 不把整帧判失败）。
        (void)any_render;
        (void)err;
        return true;
    }
    bool call(PluginCallHost& host, const Value& fn, const lift::plugin::Budget& budget,
              const std::string& plugin_name, std::size_t plugin_index, std::string* err) {
        Impl& impl = *impl_;
        if (impl.ctx == nullptr) {
            if (err != nullptr) *err = "quickjs: 插件已 shutdown";
            return false;
        }
        if (!fn.isFunction()) {
            if (err != nullptr) *err = impl.origin + ": 插件 '" + plugin_name + "' 没有 start";
            return false;
        }
        // ★ 错误 / 日志归属：本入口期间 `active_plugin` = 这个注册项；出口复位（保存-恢复）。
        const std::string saved_active = impl.active_plugin;
        impl.active_plugin = plugin_name;
        // ★ per-plugin profile 的归因键（与 `active_plugin` **同点**保存-恢复）：只给归因用。
        const std::size_t saved_active_index = impl.active_plugin_index;
        impl.active_plugin_index = plugin_index;
        // ★ 预算两件：deadline（**本线程 CPU 钟**；0 = 不限）+ op_limit（中断步长）；**每次回调重置**。
        //   ⛔ 不要沿用 render 的 20 ms / 1e6（那会让一次跑飞的回调卡住 guest 20 ms；合同 §4.5 D5）。
        // ★ CPU 钟的**首发频率标定**（Windows 主源需要，~0.8 ms）放在计时窗**之外**：
        //   它不属于任何回调。不预热的话，第一次回调的 `elapsed_us`（宿主安全网）会凭空多这一段，
        //   而 `js_cpu_ns` 又因起点在标定之后而不含它 ⇒ 读数与判据都会歪。
        (void)lift::plugin::pluginThreadCpuNs();
        // ★ 诊断起点 = 进入 `call()`（只给读数；⛔ 不是预算起点）。
        const std::uint64_t start_ns = steadyNowNs();
        // ★ **预算不在入口起算**（2026-11-21 收窄，用户裁决 D5 可改）：2 ms 只罩**用户 JS 本体**
        //   ⇒ 起点挪到 `JS_Call` 之前（见下面的 `js_start_cpu_ns`）。组 ctx / 事件对象期间没有 JS 在跑
        //   ⇒ 这里先把两个 deadline 都清 0（⛔ 不要让上一次回调的 deadline 在这段里误触）。
        impl.deadline_ns = 0;
        impl.cpu_deadline_ns = 0;
        impl.op_limit = budget.op_limit;
        impl.ops = 0;
        impl.overran = false;
        // ★ **宿主调用暂停的累计值每次回调归零**（`Impl::paused_ns`）：它只描述"本次回调里
        //   宿主替用户 JS 花了多少 CPU"，跨回调累计会让下一次的预算凭空变宽。
        impl.paused_ns = 0;
        impl.call_host = &host;
        // ★ P0：本函数 = **Run 侧入口**（ctx / 事件的构造期不算；但整段 JS + drain 都算）。
        //   为什么覆盖 drain：task 的 continuation 在这里跑，而它现在允许 `once` / `at` / `finish`。
        RunEntryScope run_entry(&impl, true);

        bool ok = true;
        std::string local_err;
        // 诊断子阶段（与 `elapsed_us` 同一对墙钟切出来的三段；⛔ 不影响预算）：
        //   build = 组 ctx / 事件对象（每次回调新建 ~20 个 JS 对象 + C 函数）
        //   js    = 用户 JS 本体（墙钟 `js_ns` + **CPU** `js_cpu_ns`；含 `ctx.log` 的 stderr 写）
        //   collect = 返回值 → TriggerSet（造 shared_ptr / 查对象表）
        std::uint64_t build_ns = 0;
        std::uint64_t js_ns = 0;      // 墙钟（诊断对照；⛔ 不是 2 ms 判据）
        std::uint64_t js_cpu_ns = 0;  // CPU（**2 ms 判据**用的就是这一段）
        std::uint64_t collect_ns = 0;
        // ★ S2a：起点 / "JS 是否真的被调过"提到 try 之外 —— 终点（与 drain）在 catch 之后。
        //   `js_called == false`（组 ctx / 事件对象失败）时**不许**用 0 当起点算 `js_ns`
        //   （那会算出一个巨大的读数 ⇒ `plugin_host.cpp` 的 `js_late` 假红）。
        std::uint64_t js_start_ns = 0;
        std::uint64_t js_start_cpu_ns = 0;
        // ★ per-plugin profile：开窗时抓的代际（窗口跨 `resetPlugins()` ⇒ 样本丢弃）。
        std::uint64_t profile_gen = 0;
        bool js_called = false;
        try {
            Value ctx_obj = Value::undefined(impl.ctx);
            {
                // `ctx` 是**每次入口新建**的值对象。
                Value built;
                if (!buildRunCtx(impl, &built)) {
                    ok = false;
                    local_err = impl.origin + ": 组 ctx 失败";
                } else {
                    ctx_obj = std::move(built);
                    // ★ `ctx.task(async (ctx) => …)` 必须拿到**这同一个** RunCtx；
                    //   `impl.current_run_ctx` 只在本入口内有效（下面复位）。
                    impl.current_run_ctx = ctx_obj.dup();
                }
            }
            const std::uint64_t built_ns = steadyNowNs();
            build_ns = built_ns >= start_ns ? built_ns - start_ns : 0;
            if (ok) {
                JSValueConst argv[1] = {ctx_obj.raw()};
                js_start_ns = steadyNowNs();  // 墙钟读数（诊断用；⛔ 不是判据）
                // ★ per-plugin profile 的窗口起点 / 代际：与 `js_start_ns` 同一刻（start 直接
                //   复用 `js_ns` ⇒ 开启时**零次**额外取钟）。
                profile_gen = impl.profile_generation;
                // ★ **预算起点 = 用户 JS 本体的 CPU 起点**（组 ctx 之后、`JS_Call` 之前）。
                js_start_cpu_ns = lift::plugin::pluginThreadCpuNs();
                impl.cpu_deadline_ns =
                    budget.deadline_ns != 0 ? js_start_cpu_ns + budget.deadline_ns : 0;
                js_called = true;
                Value ret(impl.ctx, JS_Call(impl.ctx, fn.raw(), JS_UNDEFINED, 1, argv));
                if (ret.isException()) {
                    qjs::takeException(impl.ctx, impl.origin, &local_err);
                    ok = false;
                } else if (JS_IsPromise(ret.raw())) {
                    ok = false;
                    local_err = impl.origin + ": start 必须**同步**返回（拿到 Promise ⇒ async/await 不支持）";
                } else if (!ret.isUndefined()) {
                    // ★ 用户口径：`start` 必须**同步返回 undefined**（null / 其它值都是迁移残留）。
                    ok = false;
                    local_err = impl.origin + ": start 必须返回 undefined（v1 的 Trigger 返回值已删除）";
                }
            }
        } catch (...) {
            ok = false;
            local_err = impl.origin + ": 宿主异常（C++ exception at script boundary）";
        }
        // ================= S2a 插入段：同一预算窗内 drain + 终点 =================
        // ★ 为什么 drain 在这里（`cpu_deadline_ns` 仍 armed）：QJS 的 microtask 里跑的是字节码，
        //   中断回调是唯一能打断它的机制；若先清 deadline 再 drain，一个
        //   `const f = () => Promise.resolve().then(f); f();` 会让 **guest 永久卡死且没有症状**。
        // ★ 为什么 `call_host` 的复位在 drain 之后：microtask 里的 `ctx.log` / `ctx.read` 也要有来路。
        if (js_called) {
            std::string drain_err;
            if (!drainPendingJobs(impl, &drain_err) && ok) {
                ok = false;
                local_err = drain_err.empty() ? (impl.origin + ": microtask drain 失败") : drain_err;
            }
            // ★ 终点在 drain **之后**量 ⇒ `js_ns` / `js_cpu_ns` = **入口段**（JS 本体 + microtask），
            //   读数不撒谎（方案 A；`plugin_host.cpp` 的 `js_late` 判据因此覆盖整段）。
            const std::uint64_t js_end_ns = steadyNowNs();
            js_ns = js_end_ns >= js_start_ns ? js_end_ns - js_start_ns : 0;
            const std::uint64_t js_end_cpu_ns = lift::plugin::pluginThreadCpuNs();
            const std::uint64_t js_raw_cpu_ns =
                js_end_cpu_ns >= js_start_cpu_ns ? js_end_cpu_ns - js_start_cpu_ns : 0;
            // ★ 扣掉**宿主调用暂停**（`ctx.profile.end` 一类宿主能力；见 `HostPause`）⇒ `js_cpu_ns`
            //   是"用户 JS 本体自己的 CPU"。诊断行的 `js_cpu_us` 是**扣除后**的值。
            js_cpu_ns = js_raw_cpu_ns >= impl.paused_ns ? js_raw_cpu_ns - impl.paused_ns : 0;
            // ★ per-plugin profile：start 的窗 = `js_start_ns → js_end_ns` = **JS 本体 + 本入口
            //   drain**（§设计 §2.1；⛔ 不含 `buildRunCtx` / `settleTasks`）。抛错的 start 也照记。
            if (impl.profile_on) {
                recordProfile(impl, plugin_index, ProfileKind::Start, profile_gen, js_ns);
            }
        }
        // ★ S2b：本入口 drain 出来的 continuation 可能让 task 完成 / 拒绝 ⇒ **同一入口**检查 settle
        //   （在 `call_host` 复位之前；task 拒绝要经宿主 fail）。
        settleTasks(impl, &host);
        // ★ S2b：`current_run_ctx` 只在本入口内有效（`ctx.task` 需要它；这里复位让**下一次**入口
        //   不会拿到一个已经过期的 ctx 对象）。★ P0：`ctx.once` / `ctx.at` / `ctx.delay` **不需要**
        //   它 ⇒ task continuation / 泵里可以直接用（H1 取消）。
        impl.current_run_ctx.reset();
        impl.cpu_deadline_ns = 0;
        // ★ 终点与起点同一对墙钟；范围 = 组 ctx / 事件对象 + JS_Call + collectTriggers。
        //   ⚠ 这**不是**预算窗（预算窗只有 `js_cpu_ns` 那一段，CPU 钟）—— 它只给 `gap_us` 与 `overran` 归因用。
        const std::uint64_t end_ns = steadyNowNs();
        const std::uint64_t elapsed_ns = end_ns >= start_ns ? end_ns - start_ns : 0;
        // ⛔ 只填读数；输出（含"超预算无论开关都打"那条）在 `plugin_host.cpp` 的 `runCallback`。
        lift::plugin::CallbackDiag& diag = lift::plugin::callbackDiag();
        diag.inner_ns = elapsed_ns;
        diag.build_ns = build_ns;
        diag.js_ns = js_ns;
        diag.js_cpu_ns = js_cpu_ns;  // ★ 2 ms 判据读的是它（plugin_host.cpp 的 `js_late`）
        // 宿主调用暂停的**读数**（已从 `js_cpu_ns` 里扣掉的那一段；⛔ 不是判据，只给诊断行看
        // "这 2.5 ms 是谁的"）。`host_ns`（墙钟）与它不同源，⛔ 不要交叉相减。
        diag.host_pause_ns = impl.paused_ns;
        diag.collect_ns = collect_ns;
        diag.module_load_ns = impl.module_load_ns;
        diag.inner_overran = impl.overran;
        impl.call_host = nullptr;
        impl.active_plugin = saved_active;
        impl.active_plugin_index = saved_active_index;
        if (!ok) {
            if (impl.overran) {
                local_err += "\n(plugin: 回调超出预算（deadline / op_limit）⇒ 已中断)";
            }
            if (err != nullptr) *err = local_err;  // 调用方（`runStartOne`）加注册项名字
            return false;
        }
        return true;
    }

    std::unique_ptr<Impl> impl_;
};

}  // namespace

std::unique_ptr<ScriptRuntime> makeQuickJsRuntime() { return std::make_unique<QuickJsRuntime>(); }

// =======================================================================================
// 插件装载（`--plugin` 的唯一入口；实现见上面的匿名命名空间）
//
// ★ **一个 QJS context + N 个自注册 module**（用户 2026-11-28 最终口径）：
//   · 所有 module 共用一个 runtime / context / 沙箱 / 全局 `log` / 全局 `registerPlugin`；
//   · 每个 module 顶层调 `registerPlugin`；收集顺序 = 求值顺序；
//   · 依赖 = 普通 ESM `import`（QJS 按归一化 module 名去重 / 求值一次）⇒ 宿主不发明依赖声明。
// ★ **没有 default export 路径**：module 不注册 / 注册项非法 / 求值失败 ⇒ 装载失败。
// ★ `settings` 由调用方排在**第一个**（`PluginSource.builtin=true`）；它的注册项照常 start / readout。
// ⚠ **不能** `JS_FreeValue` 一个 module 值（`quickjs.c` 的 `case JS_TAG_MODULE` 是 `abort()`）：
//   `module_value.take()` 把所有权交给 `JS_EvalFunction`。
// =======================================================================================
namespace {

// module 求值窗口（REQ-01M8S9QVBJMZKH91JCPTYWWWJN）：**每个 entry 一份**，进入时 arm、离开时
// **无条件**恢复外层的预算字段（成功 / 失败都走析构）。形状照 `pumpImpl` 的保存-恢复。
// ★ 为什么必须显式保存-恢复：`op_limit` 在 `call()` 出口并**不**清回 0（下一个入口总会重设）——
//   装载期设了忘了还原不会有任何症状，也正因如此才不能靠"下一个入口碰巧重设"。
// ★ `cpu_deadline_ns = 0`：module 窗口用**墙钟**（`deadline_ns`）+ 字节码计数，⛔ 不混回调的 CPU 钟。
//   今天 `evalPluginModule` 不会嵌套调用；将来若嵌套，这层保存-恢复就是结构保证。
struct ModuleEvalBudget {
    Impl& impl;
    std::uint64_t prev_deadline_ns;
    std::uint64_t prev_cpu_deadline_ns;
    std::uint32_t prev_op_limit;
    std::uint64_t prev_ops;
    bool prev_overran;
    std::uint64_t prev_paused_ns;

    explicit ModuleEvalBudget(Impl& i)
        : impl(i),
          prev_deadline_ns(i.deadline_ns),
          prev_cpu_deadline_ns(i.cpu_deadline_ns),
          prev_op_limit(i.op_limit),
          prev_ops(i.ops),
          prev_overran(i.overran),
          prev_paused_ns(i.paused_ns) {
        impl.deadline_ns = steadyNowNs() + kModuleLoadDeadlineNs;
        impl.cpu_deadline_ns = 0;
        impl.op_limit = kModuleLoadOpLimit;
        impl.ops = 0;
        impl.overran = false;
        impl.paused_ns = 0;
    }

    ~ModuleEvalBudget() {
        impl.deadline_ns = prev_deadline_ns;
        impl.cpu_deadline_ns = prev_cpu_deadline_ns;
        impl.op_limit = prev_op_limit;
        impl.ops = prev_ops;
        impl.overran = prev_overran;
        impl.paused_ns = prev_paused_ns;
    }

    ModuleEvalBudget(const ModuleEvalBudget&) = delete;
    ModuleEvalBudget& operator=(const ModuleEvalBudget&) = delete;

    // 解析阶段 QJS **不轮询中断**（`js_poll_interrupts` 只在字节码循环与少数内建里）⇒
    // 这些显式检查点是墙钟唯一能"事后判失败"的地方。
    bool wallExpired() const {
        return impl.deadline_ns != 0 && steadyNowNs() >= impl.deadline_ns;
    }
};

// 求值一个 module（编译 → resolve → 求值 → drain → 查 rejection）。`path` 必须已归一化。
bool evalPluginModule(Impl& impl, const PluginSource& source, std::string* err) {
    JSContext* ctx = impl.ctx;
    // ★ module 求值的独立预算（每 entry 2 s / 1 亿条）；析构时恢复外层字段。
    ModuleEvalBudget budget(impl);
    // 预算失败的错误行：**entry 路径 + 固定 marker**。中断路径保留 QJS 的
    // `<path>: interrupted\n<stack>`，只在后面补一行 marker；显式墙钟检查点没有异常可取，
    // 直接构造完整一句。⛔ 只在 `overran` / 显式检查点命中时调用（插件自己的异常不许误标）。
    const std::string budget_reason =
        source.path + ": plugin module 求值超出预算（deadline / op_limit）⇒ 已中断（装载失败）";
    const auto mark_budget_failure = [&budget_reason, &source](std::string* out, bool with_detail) {
        if (out == nullptr) return;
        if (!with_detail || out->empty()) {
            *out = budget_reason;
            return;
        }
        // 详情可能来自 `impl.origin`（多 entry 时不一定是本 entry）⇒ 保证 entry 路径出现在 err 里。
        if (out->find(source.path) == std::string::npos) *out = source.path + ": " + *out;
        *out += "\n(" + budget_reason + ")";
    };
    Value module_value(ctx, JS_Eval(ctx, source.source.c_str(), source.source.size(), source.path.c_str(),
                                    JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | tsFlags(source.path)));
    if (module_value.isException()) {
        qjs::takeException(ctx, source.path, err);
        appendModuleErrorAt(impl, err);
        return false;
    }
    if (JS_ResolveModule(ctx, module_value.raw()) < 0) {
        qjs::takeException(ctx, source.path, err);
        appendModuleErrorAt(impl, err);
        module_value.take();  // module 值不能 FreeValue
        return false;
    }
    // ★ 显式墙钟检查点 ①（紧跟 `JS_ResolveModule`）：QJS 的**解析 / 解析 import 图**阶段不轮询
    //   中断（`js_poll_interrupts` 只在字节码循环与少数内建里）⇒ 超长解析可能跑过 2 s 而中断
    //   回调一次都不来。这里事后判失败（不能中途打断）。module 值只能 `take()` 漏掉。
    if (budget.wallExpired()) {
        mark_budget_failure(err, false);
        module_value.take();
        return false;
    }
    Value eval_ret(ctx, JS_EvalFunction(ctx, module_value.take()));
    if (eval_ret.isException()) {
        qjs::takeException(ctx, source.path, err);
        appendModuleErrorAt(impl, err);
        // ★ 只有本窗口真的被预算打断（`overran`）才贴"预算"标签：插件自己先干 1.5 s 再
        //   `throw` 这类异常，⛔ 不许被误标成超预算。
        if (impl.overran) mark_budget_failure(err, true);
        return false;
    }
    std::string drain_err;
    if (!drainPendingJobs(impl, &drain_err)) {
        if (err != nullptr) {
            *err = drain_err.empty() ? (source.path + ": 插件求值失败") : drain_err;
            // drain 里的中断（microtask 忙等）同样属于 module 求值窗口 ⇒ 同样贴预算标签。
            if (impl.overran) mark_budget_failure(err, true);
        }
        return false;
    }
    const JSPromiseStateEnum promise_state = JS_PromiseState(ctx, eval_ret.raw());
    if (promise_state == JS_PROMISE_REJECTED) {
        Value reason(ctx, JS_PromiseResult(ctx, eval_ret.raw()));
        formatThrownValue(ctx, source.path, reason.raw(), err);
        // ★ module 求值被打断时，QJS 把 `interrupted` 作为 **module promise 的 reject reason**
        //   （不是同步异常）⇒ 这里同样只在 `overran` 时贴预算标签；插件自己的 rejection 不误标。
        if (impl.overran) mark_budget_failure(err, true);
        return false;
    }
    if (promise_state == JS_PROMISE_PENDING) {
        if (err != nullptr) {
            *err = source.path +
                   ": 插件顶层 await 没有可执行的异步来源（module 求值未完成；回调必须同步）";
        }
        return false;
    }
    // ★ 显式墙钟检查点 ②（drain / promise 检查之后、成功返回之前）：兜住"求值 + drain 都跑完
    //   但整段已经超了 2 s"的形态（例如只调 native builtin、字节码不到一次中断）。
    if (budget.wallExpired()) {
        mark_budget_failure(err, false);
        return false;
    }
    return true;
}

}  // namespace

std::unique_ptr<PluginScript> makeQuickJsPlugin(const std::vector<PluginSource>& sources,
                                                const PluginLoadOptions& opts, std::string* err) {
    if (sources.empty()) {
        if (err != nullptr) *err = "quickjs: 没有插件模块";
        return nullptr;
    }
    const std::string origin = !opts.origin.empty() ? opts.origin : sources[0].path;
    std::unique_ptr<Impl> impl = createImpl(origin, opts.font, err);
    if (impl == nullptr) return nullptr;
    // ★ per-plugin profile 的开关：**module 求值之前**落进 Impl —— `registerPlugin` 的
    //   `plugins.push_back` 同一处按它决定要不要建槽；`start` 在 `startAll` 里跑（更晚）。
    //   关着时 = false（缺省）⇒ 整条机制一个字节都不碰。
    impl->profile_on = opts.plugin_profile;
    JSContext* ctx = impl->ctx;

    // ★ 插件上下文独有的两个全局（⛔ 不装在 `createImpl`：classic / hud 回退没有它们）。
    //   必须在 module 求值之前：module 顶层就可能用 `log` / `registerPlugin`。
    {
        std::string log_err;
        if (!installGlobalLog(*impl, &log_err)) {
            if (err != nullptr) *err = origin + ": " + log_err;
            return nullptr;
        }
        std::string reg_err;
        if (!installGlobalRegisterPlugin(*impl, &reg_err)) {
            if (err != nullptr) *err = origin + ": " + reg_err;
            return nullptr;
        }
    }

    // ---- module loader：允许边界 = plugin 根（若有）∪ 每个入口的目录（兜底） ----
    // ★ 2026-11-28（插件布局 v2）：`routes/` 里的路由入口要能 `import "../lib/x.ts"` ⇒ 边界从
    //   "入口所在目录" 放宽到 **plugin 根**（生产 = settings 所在目录，即 `scripts/plugins`）。
    //   ⛔ 解析语义没变：`moduleNormalize` 仍以 **base_name 的目录**为基准，这里只是"落在哪个根
    //   之内"的判据变宽；越出 plugin 根仍拒。
    // ★ 每个 entry 的目录仍进 roots（兜底）：外部路径 / 测试夹具不在 plugin 根下，靠它自己的目录；
    //   `PluginSource::root` 非空时按它声明（`initFromFiles` 对根下的 entry 填 plugin 根）。
    impl->module_entry_is_path = true;
    const auto push_module_root = [&impl](const std::string& root) {
        if (root.empty()) return;
        const std::string normalized = normalizePath(root);
        if (normalized.empty()) return;
        for (const std::string& seen : impl->module_roots) {
            if (seen == normalized) return;
        }
        impl->module_roots.push_back(normalized);
    };
    push_module_root(opts.plugin_root);
    for (const PluginSource& source : sources) {
        push_module_root(source.root);
        push_module_root(pathDirName(source.path));
        impl->module_sources[source.path] = source.source;
    }
    JS_SetModuleLoaderFunc(impl->rt, moduleNormalize, moduleLoad, impl.get());

    // ★ 诊断（`module_load_us`）：装载 = 编译 + resolve + 求值 + drain。它**在** `call()` 的预算起点
    //   **之前**完成 ⇒ 2 ms 不含装载；这个读数用来证明（而不是声称）这一点。
    const std::uint64_t module_load_start_ns = steadyNowNs();
    for (const PluginSource& source : sources) {
        const std::size_t before = impl->plugins.size();
        impl->register_builtin = source.builtin;
        std::string load_err;
        const bool ok = evalPluginModule(*impl, source, &load_err);
        impl->register_builtin = false;
        if (!ok) {
            if (err != nullptr) *err = load_err.empty() ? (source.path + ": 插件装载失败") : load_err;
            return nullptr;
        }
        if (impl->plugins.size() == before) {
            if (err != nullptr) {
                *err = source.path +
                       ": 模块没有调用 registerPlugin（entry 必须注册至少一个插件；依赖可以只 import）";
            }
            return nullptr;
        }
    }
    impl->module_load_ns = steadyNowNs() - module_load_start_ns;  // 诊断：见上面的起点注

    // ---- `ctx.params`（只读：非 writable ⇒ strict 下赋值抛 TypeError）----
    //   ★ 来源 = `--plugin-param <json>` 覆盖的**扁平测试视图**（key = 域内 key，值 = string）；
    //     主业务走 `ctx.config`。同名 key 的"后写覆盖"在 CLI 侧合并完成（这里只按键值装入）。
    Value params = qjs::newObject(ctx);
    if (params.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = origin + ": 分配 ctx.params 失败";
        return nullptr;
    }
    if (opts.params != nullptr) {
        for (const auto& kv : *opts.params) {
            if (!defineReadOnly(ctx, params.raw(), kv.first.c_str(), qjs::newString(ctx, kv.second))) {
                if (err != nullptr) *err = origin + ": 写 ctx.params['" + kv.first + "'] 失败";
                return nullptr;
            }
        }
    }
    impl->plugin_params = std::move(params);

    // ---- `ctx.ui.state` 的数据面（宿主本地 JS 状态；RenderCtx.ui 的写入面）----
    impl->ui_data = qjs::newObject(ctx);
    if (impl->ui_data.isException()) {
        qjs::clearException(ctx);
        if (err != nullptr) *err = origin + ": 分配 ctx.ui.state 失败";
        return nullptr;
    }

    return std::make_unique<QuickJsPluginScript>(std::move(impl));
}

// 测试便利：单个 source（无内置 settings 预加载；生产路径只用 vector 版）。
std::unique_ptr<PluginScript> makeQuickJsPlugin(const std::string& source, const PluginLoadOptions& opts,
                                                std::string* err) {
    std::vector<PluginSource> sources;
    sources.push_back({opts.origin, source, false, std::string()});
    return makeQuickJsPlugin(sources, opts, err);
}

}  // namespace lift::ui
